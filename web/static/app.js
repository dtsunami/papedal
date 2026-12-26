/* Papedal Studio — Pure Digital Spartan-6 FPGA PCM Streamer (32 kHz -> 48 kHz AudioWorklet)
 * + Poly-8 WebAudio Synth, 4x-Oversampled Distortion Pedal & Akai MPK mini 3 DAW Router */
(() => {
  "use strict";

  // ---------------------------------------------------------------------------
  // 1. Preset & Distortion Definitions (Mapped 1:1 with Spartan-6 Firmware!)
  // ---------------------------------------------------------------------------
  const SYNTH_PRESETS = [
    {
      name: "Juno-106 Lush Poly",
      osc1: "sawtooth",
      osc2: "square",
      detuneCents: 11,
      subLevel: 0.35,
      fmAmount: 0,
      cutoff: 0.64,
      reso: 0.25,
      timbre: 0.45,
      attack: 0.06,
      decay: 0.45,
      release: 0.32,
      chorus: true,
    },
    {
      name: "Prophet / SID Saw Brass",
      osc1: "sawtooth",
      osc2: "sawtooth",
      detuneCents: 18,
      subLevel: 0.22,
      fmAmount: 0,
      cutoff: 0.56,
      reso: 0.36,
      timbre: 0.55,
      attack: 0.12,
      decay: 0.55,
      release: 0.38,
      chorus: true,
    },
    {
      name: "C64 SID 6581 PWM Acid",
      osc1: "square",
      osc2: "sawtooth",
      detuneCents: 5,
      subLevel: 0.42,
      fmAmount: 0,
      cutoff: 0.44,
      reso: 0.77,
      timbre: 0.30,
      attack: 0.01,
      decay: 0.38,
      release: 0.25,
      chorus: false,
    },
    {
      name: "SID RingMod / DX Bell",
      osc1: "sine",
      osc2: "triangle",
      detuneCents: 3,
      subLevel: 0.15,
      fmAmount: 380,
      cutoff: 0.85,
      reso: 0.22,
      timbre: 0.52,
      attack: 0.01,
      decay: 0.62,
      release: 0.56,
      chorus: true,
    },
    {
      name: "Reese Neuro Sub Bass",
      osc1: "sawtooth",
      osc2: "sawtooth",
      detuneCents: 28,
      subLevel: 0.68,
      fmAmount: 95,
      cutoff: 0.36,
      reso: 0.50,
      timbre: 0.72,
      attack: 0.04,
      decay: 0.65,
      release: 0.25,
      chorus: false,
    },
    {
      name: "YM2149 Arcade Chip Lead",
      osc1: "square",
      osc2: "square",
      detuneCents: 7,
      subLevel: 0.5,
      fmAmount: 0,
      cutoff: 0.89,
      reso: 0.14,
      timbre: 0.50,
      attack: 0.005,
      decay: 0.32,
      release: 0.14,
      chorus: false,
    },
  ];

  // Order matches Spartan-6 CC 80 (0=Tube, 1=Rat, 2=Wavefolder, 3=8BitFuzz, 4=DoomOctave)
  const DIST_MODES = ["tube", "rat", "wavefolder", "bitfuzz", "doom"];

  // Split-mode key group actions relative to splitBaseNote (0..11 = first octave of MPK mini!)
  // Keys 12..24 (upper octave+) remain live playable synth keys on Spartan-6 & WebAudio!
  const SPLIT_KEY_ACTIONS = {
    0:  { zone: "pedal", badge: "DIST ON/OFF", label: "Toggle FPGA Distortion Stomp", fn: () => togglePedal() },
    1:  { zone: "pedal", badge: "TUBE",        label: "FPGA Circuit: Tube Scream",    fn: () => setDistMode("tube", true) },
    2:  { zone: "pedal", badge: "RAT",         label: "FPGA Circuit: Rat Crunch",     fn: () => setDistMode("rat", true) },
    3:  { zone: "pedal", badge: "FOLDER",      label: "FPGA Circuit: Wavefolder",     fn: () => setDistMode("wavefolder", true) },
    4:  { zone: "pedal", badge: "8BIT FUZZ",   label: "FPGA Circuit: 8-Bit Fuzz",     fn: () => setDistMode("bitfuzz", true) },
    5:  { zone: "pedal", badge: "CAB SIM",     label: "Toggle 4x12 Cabinet Sim",      fn: () => toggleCabSim() },
    6:  { zone: "synth", badge: "JUNO",        label: "Preset: FPGA Juno Poly",       fn: () => loadPreset(0) },
    7:  { zone: "synth", badge: "BRASS",       label: "Preset: SID Saw Brass",        fn: () => loadPreset(1) },
    8:  { zone: "synth", badge: "SID ACID",    label: "Preset: C64 PWM Acid",         fn: () => loadPreset(2) },
    9:  { zone: "synth", badge: "RING BELL",   label: "Preset: SID RingMod Bell",     fn: () => loadPreset(3) },
    10: { zone: "ctrl",  badge: "REC LOOP",    label: "Toggle DAW Loop Capture",      fn: () => toggleLooperRecord() },
    11: { zone: "ctrl",  badge: "ALL KEYS",    label: "Swap -> All-Keys Capture",     fn: () => setKeyMode("capture") },
  };

  // ---------------------------------------------------------------------------
  // 2. Application State
  // ---------------------------------------------------------------------------
  const ui = {
    engineSelect: "auto",   // "auto" | "fpga" | "hybrid" | "webaudio"
    fpgaStreaming: false,
    fpgaSrKhz: 20,
    fpgaFps: 0,
    fpgaDrops: 0,
    fpgaVoices: 0,
    fpgaLastPacketAt: 0,
    lastLocalPedalEditAt: 0,

    keyMode: "capture",     // "capture" (all 25 keys) | "split" (low 12 keys = pedal/preset swap, top 13 = synth)
    splitBaseNote: 48,      // C3 default on MPK mini 3
    learningBase: false,
    presetIdx: 0,
    cutoff: 0.64,
    reso: 0.25,
    timbre: 0.45,
    attack: 0.06,
    decay: 0.45,
    release: 0.32,
    synthVol: 0.82,
    chorusOn: true,
    delayOn: false,
    arpOn: false,
    pitchBendSemis: 0,

    // Distortion Pedal Plugin (controls BOTH Spartan-6 hardware distortion & WebAudio fallback!)
    pedalEngaged: false,
    distMode: "tube",
    drive: 0.58,
    mix: 0.85,
    tone: 0.66,
    pedalOut: 0.72,
    cabSimOn: true,
    extAudioOn: false,

    // Hardware Link (server-side raw MPK -> FPGA pass-through)
    hwMirror: true,

    // DAW Looper
    bpm: 116,
    bars: 2,
    playing: false,
    recording: false,
    metroOn: false,
    armedTrack: 0,
    loopStartTime: 0,
    lastLoopBeat: -1,
    tracks: [
      { name: "TRK 1 · LEAD",  muted: false, events: [], activeNotes: new Map() },
      { name: "TRK 2 · CHORD", muted: false, events: [], activeNotes: new Map() },
      { name: "TRK 3 · BASS",  muted: false, events: [], activeNotes: new Map() },
      { name: "TRK 4 · DRUMS", muted: false, events: [], activeNotes: new Map() },
    ],

    // Arpeggiator
    heldNotes: [],
    arpIdx: 0,
    lastArpStepTime: 0,
    arpCurrentNote: null,

    // WAV Master Capture (capped at ~180s stereo 48kHz to prevent browser RAM bloat)
    wavRecording: false,
    wavBuffersL: [],
    wavBuffersR: [],
    wavMaxChunks: 2200,
  };

  function effectiveEngine() {
    if (ui.engineSelect === "auto") {
      return ui.fpgaStreaming ? "fpga" : "webaudio";
    }
    return ui.engineSelect;
  }

  function useLocalWebSynth() {
    const mode = effectiveEngine();
    return mode === "webaudio" || mode === "hybrid";
  }

  function useFpgaPcmAudio() {
    const mode = effectiveEngine();
    return mode === "fpga" || mode === "hybrid";
  }

  // ---------------------------------------------------------------------------
  // 3. AudioWorklet Resampler (32,000 Hz Spartan-6 PCM -> 48,000 Hz WebAudio)
  //    Drift-compensated fractional interpolation + 20 ms jitter ring buffer
  // ---------------------------------------------------------------------------
  const FPGA_WORKLET_CODE = `
    class FpgaPcmProcessor extends AudioWorkletProcessor {
      constructor() {
        super();
        this.cap = 16384;
        this.mask = 16383;
        this.ring = new Float32Array(this.cap);
        this.wr = 0;
        this.rd = 0.0;
        this.avail = 0.0;
        this.primed = false;
        this.lastSample = 0.0;
        this.fpgaRate = 20000;
        this.baseRatio = this.fpgaRate / sampleRate;

        this.port.onmessage = (ev) => {
          const msg = ev.data;
          if (msg && msg.sr) {
            this.fpgaRate = msg.sr;
            this.baseRatio = this.fpgaRate / sampleRate;
            return;
          }
          const pcm16 = msg;
          if (!pcm16 || !pcm16.length) return;
          const n = pcm16.length;
          if (this.avail + n > this.cap - 256) {
            // Drop excess stale samples if tab was backgrounded so latency snaps right back to 20ms
            const drop = (this.avail + n) - 1024;
            this.rd = (this.rd + drop) % this.cap;
            this.avail -= drop;
          }
          let w = this.wr;
          for (let i = 0; i < n; i++) {
            this.ring[w] = pcm16[i] * 0.000030517578125; // / 32768.0
            w = (w + 1) & this.mask;
          }
          this.wr = w;
          this.avail += n;
          if (!this.primed && this.avail >= 640) {
            this.primed = true; // 20 ms jitter cushion @ 32 kHz
          }
        };
      }

      process(inputs, outputs) {
        const outL = outputs[0][0];
        const outR = outputs[0][1] || outL;
        const frames = outL.length;

        if (!this.primed) {
          for (let i = 0; i < frames; i++) {
            this.lastSample *= 0.96;
            outL[i] = this.lastSample;
            outR[i] = this.lastSample;
          }
          return true;
        }

        // Gentle proportional clock-drift servo keeping buffer centered near 768 samples (24 ms)
        const err = this.avail - 768.0;
        let step = this.baseRatio + err * 0.0000025;
        const minStep = this.baseRatio * 0.994;
        const maxStep = this.baseRatio * 1.006;
        if (step < minStep) step = minStep;
        if (step > maxStep) step = maxStep;

        for (let i = 0; i < frames; i++) {
          if (this.avail < 2.0) {
            this.primed = false;
            this.lastSample *= 0.96;
            outL[i] = this.lastSample;
            outR[i] = this.lastSample;
            continue;
          }
          const idx0 = this.rd | 0;
          const frac = this.rd - idx0;
          const s0 = this.ring[idx0 & this.mask];
          const s1 = this.ring[(idx0 + 1) & this.mask];
          const s = s0 + (s1 - s0) * frac;
          this.lastSample = s;
          outL[i] = s;
          outR[i] = s;

          this.rd += step;
          if (this.rd >= this.cap) this.rd -= this.cap;
          this.avail -= step;
        }
        return true;
      }
    }
    registerProcessor("fpga-pcm-processor", FpgaPcmProcessor);
  `;

  // ---------------------------------------------------------------------------
  // 4. WebAudio 48 kHz Audio Graph (FPGA PCM Bus + Poly-8 Synth + Pedal + Cab)
  // ---------------------------------------------------------------------------
  let ctx = null;
  let fpgaWorkletNode = null;
  let fpgaBusGain = null;
  let fpgaDirectGain = null;
  let fpgaCabInGain = null;
  let fpgaCabHP = null;
  let fpgaCabMid = null;
  let fpgaCabPeak = null;
  let fpgaCabLP = null;

  let synthBus = null;
  let drumBus = null;
  let extSourceNode = null;
  let extStream = null;
  let prePedalBus = null;

  // WebAudio Distortion Pedal Nodes (for local synth & PC Guitar/Line-In)
  let dryGain = null;
  let wetInFilterHP = null;
  let wetPreGain = null;
  let shaperNode = null;
  let wetToneLP = null;
  let cabHP = null;
  let cabMidScoop = null;
  let cabResPeak = null;
  let cabLP = null;
  let wetOutGain = null;
  let bypassCabGain = null;
  let cabPathGain = null;
  let postPedalBus = null;

  // Stereo Chorus & Ping-Pong Delay
  let chorusDry = null;
  let chorusWet = null;
  let delaySend = null;
  let delayNodeL = null;
  let delayNodeR = null;
  let delayFb = null;

  // Master Limiter + Analyzer + WAV Recorder
  let masterComp = null;
  let masterGain = null;
  let analyser = null;
  let wavTapNode = null;

  // Fallback ring buffer if AudioWorklet is unavailable
  let fallbackRing = null;
  let fallbackWr = 0;
  let fallbackRd = 0;
  let fallbackAvail = 0;

  const activeVoices = new Map();
  const MAX_VOICES = 10;

  function midiToHz(note) {
    return 440 * Math.pow(2, (note - 69) / 12);
  }

  function cutoffNormToHz(n) {
    return 80 * Math.pow(181.25, Math.max(0, Math.min(1, n)));
  }

  function toneNormToHz(n) {
    return 650 * Math.pow(16.9, Math.max(0, Math.min(1, n)));
  }

  function makeDistortionCurve(mode, driveNorm) {
    const samples = 8192;
    const curve = new Float32Array(samples);
    for (let i = 0; i < samples; i++) {
      const x = (i * 2) / (samples - 1) - 1;
      let y = x;
      if (mode === "tube") {
        const pre = x * (0.8 + driveNorm * 9.5);
        y = pre >= 0 ? Math.tanh(pre * 1.15) : Math.tanh(pre * 0.82) * 0.92;
      } else if (mode === "rat") {
        const pre = x * (1.2 + driveNorm * 22);
        y = Math.max(-0.88, Math.min(0.88, pre / (1 + Math.abs(pre) * 0.38)));
        y = Math.tanh(y * 1.5);
      } else if (mode === "wavefolder") {
        const folds = 1 + driveNorm * 6.5;
        y = Math.tanh(Math.sin(x * folds * Math.PI * 0.65) * 1.25);
      } else if (mode === "bitfuzz") {
        const pre = Math.tanh(x * (1.5 + driveNorm * 16));
        const levels = Math.max(3, Math.round(28 - driveNorm * 24));
        y = Math.round(pre * levels) / levels;
      } else if (mode === "doom") {
        const pre = x * (1.5 + driveNorm * 18);
        const oct = (Math.abs(Math.tanh(pre)) * 1.6 - 0.45) * 0.55;
        const fuzz = Math.tanh(pre * 1.4) * 0.65;
        y = Math.tanh(oct + fuzz);
      }
      curve[i] = Math.max(-0.98, Math.min(0.98, y));
    }
    return curve;
  }

  async function initAudioEngine() {
    if (ctx) {
      if (ctx.state === "suspended") await ctx.resume();
      return;
    }
    const AudioCtx = window.AudioContext || window.webkitAudioContext;
    ctx = new AudioCtx({ latencyHint: "interactive", sampleRate: 48000 });

    synthBus = ctx.createGain();
    synthBus.gain.value = ui.synthVol;

    drumBus = ctx.createGain();
    drumBus.gain.value = 0.85;

    // --- Pure Digital Spartan-6 FPGA PCM Stream Bus (+ optional 4x12 Cab Sim when FPGA Distortion is engaged) ---
    fpgaBusGain = ctx.createGain();
    fpgaDirectGain = ctx.createGain();
    fpgaCabInGain = ctx.createGain();

    fpgaCabHP = ctx.createBiquadFilter();
    fpgaCabHP.type = "highpass";
    fpgaCabHP.frequency.value = 82;
    fpgaCabHP.Q.value = 1.05;

    fpgaCabMid = ctx.createBiquadFilter();
    fpgaCabMid.type = "peaking";
    fpgaCabMid.frequency.value = 480;
    fpgaCabMid.Q.value = 1.2;
    fpgaCabMid.gain.value = -3.2;

    fpgaCabPeak = ctx.createBiquadFilter();
    fpgaCabPeak.type = "peaking";
    fpgaCabPeak.frequency.value = 2350;
    fpgaCabPeak.Q.value = 1.3;
    fpgaCabPeak.gain.value = 3.8;

    fpgaCabLP = ctx.createBiquadFilter();
    fpgaCabLP.type = "lowpass";
    fpgaCabLP.frequency.value = 5400;
    fpgaCabLP.Q.value = 0.9;

    const fpgaPostCabBus = ctx.createGain();
    fpgaBusGain.connect(fpgaDirectGain).connect(fpgaPostCabBus);
    fpgaBusGain
      .connect(fpgaCabInGain)
      .connect(fpgaCabHP)
      .connect(fpgaCabMid)
      .connect(fpgaCabPeak)
      .connect(fpgaCabLP)
      .connect(fpgaPostCabBus);

    // Load AudioWorklet for click-free 32 kHz -> 48 kHz Spartan-6 PCM playback
    if (ctx.audioWorklet) {
      try {
        const blob = new Blob([FPGA_WORKLET_CODE], { type: "application/javascript" });
        const url = URL.createObjectURL(blob);
        await ctx.audioWorklet.addModule(url);
        URL.revokeObjectURL(url);
        fpgaWorkletNode = new AudioWorkletNode(ctx, "fpga-pcm-processor", {
          numberOfInputs: 0,
          numberOfOutputs: 1,
          outputChannelCount: [2],
        });
        fpgaWorkletNode.port.postMessage({ sr: ui.fpgaSrKhz * 1000 });
        fpgaWorkletNode.connect(fpgaBusGain);
      } catch (err) {
        console.warn("AudioWorklet fallback:", err);
      }
    }

    if (!fpgaWorkletNode) {
      fallbackRing = new Float32Array(16384);
      const sp = ctx.createScriptProcessor(512, 0, 2);
      const ratio = 32000 / ctx.sampleRate;
      sp.onaudioprocess = (ev) => {
        const outL = ev.outputBuffer.getChannelData(0);
        const outR = ev.outputBuffer.getChannelData(1);
        for (let i = 0; i < outL.length; i++) {
          if (fallbackAvail < 2) {
            outL[i] = 0;
            outR[i] = 0;
            continue;
          }
          const i0 = fallbackRd | 0;
          const frac = fallbackRd - i0;
          const s = fallbackRing[i0 & 16383] * (1 - frac) + fallbackRing[(i0 + 1) & 16383] * frac;
          outL[i] = s;
          outR[i] = s;
          fallbackRd = (fallbackRd + ratio) % 16384;
          fallbackAvail -= ratio;
        }
      };
      sp.connect(fpgaBusGain);
    }

    // --- Stereo Juno-style BBD Chorus on Local WebAudio Synth Bus -> Pre-Pedal Bus ---
    prePedalBus = ctx.createGain();
    chorusDry = ctx.createGain();
    chorusWet = ctx.createGain();
    synthBus.connect(chorusDry);
    chorusDry.connect(prePedalBus);

    const chDelayL = ctx.createDelay(0.05);
    const chDelayR = ctx.createDelay(0.05);
    chDelayL.delayTime.value = 0.014;
    chDelayR.delayTime.value = 0.019;

    const lfoL = ctx.createOscillator();
    const lfoR = ctx.createOscillator();
    lfoL.frequency.value = 0.58;
    lfoR.frequency.value = 0.83;
    const lfoDepthL = ctx.createGain();
    const lfoDepthR = ctx.createGain();
    lfoDepthL.gain.value = 0.0028;
    lfoDepthR.gain.value = 0.0031;
    lfoL.connect(lfoDepthL).connect(chDelayL.delayTime);
    lfoR.connect(lfoDepthR).connect(chDelayR.delayTime);
    lfoL.start();
    lfoR.start();

    const chMerger = ctx.createChannelMerger(2);
    synthBus.connect(chDelayL).connect(chMerger, 0, 0);
    synthBus.connect(chDelayR).connect(chMerger, 0, 1);
    chMerger.connect(chorusWet).connect(prePedalBus);

    // --- Local WebAudio PAPEDAL DRIVE Insert (for WebAudio synth & PC Guitar Line-In) ---
    dryGain = ctx.createGain();
    wetInFilterHP = ctx.createBiquadFilter();
    wetInFilterHP.type = "highpass";
    wetInFilterHP.frequency.value = 95;

    wetPreGain = ctx.createGain();
    wetPreGain.gain.value = 1.0;

    shaperNode = ctx.createWaveShaper();
    shaperNode.oversample = "4x";
    shaperNode.curve = makeDistortionCurve(ui.distMode, ui.drive);

    wetToneLP = ctx.createBiquadFilter();
    wetToneLP.type = "lowpass";
    wetToneLP.Q.value = 0.75;

    cabHP = ctx.createBiquadFilter();
    cabHP.type = "highpass";
    cabHP.frequency.value = 82;
    cabHP.Q.value = 1.1;

    cabMidScoop = ctx.createBiquadFilter();
    cabMidScoop.type = "peaking";
    cabMidScoop.frequency.value = 480;
    cabMidScoop.Q.value = 1.2;
    cabMidScoop.gain.value = -3.5;

    cabResPeak = ctx.createBiquadFilter();
    cabResPeak.type = "peaking";
    cabResPeak.frequency.value = 2350;
    cabResPeak.Q.value = 1.35;
    cabResPeak.gain.value = 4.2;

    cabLP = ctx.createBiquadFilter();
    cabLP.type = "lowpass";
    cabLP.frequency.value = 5100;
    cabLP.Q.value = 0.95;

    bypassCabGain = ctx.createGain();
    cabPathGain = ctx.createGain();
    wetOutGain = ctx.createGain();
    postPedalBus = ctx.createGain();

    prePedalBus.connect(dryGain).connect(postPedalBus);
    prePedalBus.connect(wetInFilterHP).connect(wetPreGain).connect(shaperNode).connect(wetToneLP);
    wetToneLP.connect(bypassCabGain).connect(wetOutGain);
    wetToneLP.connect(cabHP).connect(cabMidScoop).connect(cabResPeak).connect(cabLP).connect(cabPathGain).connect(wetOutGain);
    wetOutGain.connect(postPedalBus);

    // Stereo Ping-Pong Tape Delay (shared by both FPGA PCM stream & WebAudio bus!)
    delaySend = ctx.createGain();
    delayNodeL = ctx.createDelay(1.0);
    delayNodeR = ctx.createDelay(1.0);
    delayNodeL.delayTime.value = 0.26;
    delayNodeR.delayTime.value = 0.39;
    delayFb = ctx.createGain();
    delayFb.gain.value = 0.36;
    const delayLP = ctx.createBiquadFilter();
    delayLP.type = "lowpass";
    delayLP.frequency.value = 2800;
    const delayMerger = ctx.createChannelMerger(2);

    postPedalBus.connect(delaySend);
    fpgaPostCabBus.connect(delaySend);
    delaySend.connect(delayLP);
    delayLP.connect(delayNodeL);
    delayNodeL.connect(delayNodeR);
    delayNodeR.connect(delayFb).connect(delayLP);
    delayNodeL.connect(delayMerger, 0, 0);
    delayNodeR.connect(delayMerger, 0, 1);

    // Master Bus + Glue Compressor + Spectrum/Waveform Analyzer
    masterComp = ctx.createDynamicsCompressor();
    masterComp.threshold.value = -10;
    masterComp.knee.value = 12;
    masterComp.ratio.value = 3.5;
    masterComp.attack.value = 0.004;
    masterComp.release.value = 0.14;

    masterGain = ctx.createGain();
    masterGain.gain.value = 0.92;

    analyser = ctx.createAnalyser();
    analyser.fftSize = 2048;
    analyser.smoothingTimeConstant = 0.82;

    fpgaPostCabBus.connect(masterComp);
    postPedalBus.connect(masterComp);
    delayMerger.connect(masterComp);
    drumBus.connect(masterComp);
    masterComp.connect(masterGain);
    masterGain.connect(analyser);
    analyser.connect(ctx.destination);

    // Bounded-RAM WAV Master Recorder Tap (records pure FPGA PCM + DAW mix!)
    wavTapNode = ctx.createScriptProcessor(4096, 2, 2);
    wavTapNode.onaudioprocess = (ev) => {
      if (!ui.wavRecording) return;
      if (ui.wavBuffersL.length >= ui.wavMaxChunks) {
        // Auto-stop & save at ~188 seconds so browser RAM never runs away
        stopAndSaveWav();
        return;
      }
      ui.wavBuffersL.push(new Float32Array(ev.inputBuffer.getChannelData(0)));
      ui.wavBuffersR.push(new Float32Array(ev.inputBuffer.getChannelData(1)));
    };
    const silentZero = ctx.createGain();
    silentZero.gain.value = 0;
    masterGain.connect(wavTapNode);
    wavTapNode.connect(silentZero).connect(ctx.destination);

    syncAudioParams();
    syncAllFpgaParams();

    document.getElementById("audioUnlockOverlay").classList.add("hidden");
    document.getElementById("audioLed").classList.add("live");
  }

  function ingestFpgaBinaryPacket(arrayBuf) {
    if (!arrayBuf || arrayBuf.byteLength < 8) return;
    const u8 = new Uint8Array(arrayBuf);
    // Verify 'PC' magic header (0x50 0x43)
    if (u8[0] !== 0x50 || u8[1] !== 0x43) return;

    const srKhz = (u8[2] === 32 || u8[2] === 20) ? u8[2] : 20;
    const telem = u8[3];
    if (srKhz !== ui.fpgaSrKhz) {
      ui.fpgaSrKhz = srKhz;
      if (fpgaWorkletNode) fpgaWorkletNode.port.postMessage({ sr: srKhz * 1000 });
    }
    ui.fpgaVoices = telem & 0x07;
    ui.fpgaLastPacketAt = performance.now();
    if (performance.now() - ui.lastLocalPedalEditAt > 450) {
      const hwDistOn = Boolean(telem & 0x08);
      const hwModeIdx = (telem >> 4) & 0x07;
      if (hwDistOn !== ui.pedalEngaged && !ui.extAudioOn) {
        ui.pedalEngaged = hwDistOn;
        document.getElementById("pedalPanel").classList.toggle("engaged", ui.pedalEngaged);
        document.getElementById("pedalLed").classList.toggle("on", ui.pedalEngaged);
        document.getElementById("pedalStateText").textContent = ui.pedalEngaged
          ? `ENGAGED · ${ui.distMode.toUpperCase()}`
          : "BYPASSED";
        syncAudioParams();
      }
      if (hwModeIdx < DIST_MODES.length && DIST_MODES[hwModeIdx] !== ui.distMode && !ui.extAudioOn) {
        ui.distMode = DIST_MODES[hwModeIdx];
        document.querySelectorAll("#circuitSelector .c-btn").forEach((b) => {
          b.classList.toggle("active", b.dataset.mode === ui.distMode);
        });
        document.getElementById("pedalStateText").textContent = ui.pedalEngaged
          ? `ENGAGED · ${ui.distMode.toUpperCase()}`
          : "BYPASSED";
        syncAudioParams();
      }
    }
    if (!ui.fpgaStreaming) {
      ui.fpgaStreaming = true;
      syncAudioParams();
      updateTopPills();
    }

    if (!ctx || !useFpgaPcmAudio()) return;

    const bytePayloadLen = arrayBuf.byteLength - 4;
    const sampleCount = bytePayloadLen >> 1;
    const dv = new DataView(arrayBuf, 4, bytePayloadLen);
    const pcm16 = new Int16Array(sampleCount);
    for (let i = 0; i < sampleCount; i++) {
      pcm16[i] = dv.getInt16(i << 1, true);
    }

    if (fpgaWorkletNode) {
      fpgaWorkletNode.port.postMessage(pcm16, [pcm16.buffer]);
    } else if (fallbackRing) {
      for (let i = 0; i < sampleCount; i++) {
        fallbackRing[fallbackWr] = pcm16[i] / 32768.0;
        fallbackWr = (fallbackWr + 1) & 16383;
      }
      fallbackAvail = Math.min(15000, fallbackAvail + sampleCount);
    }
  }

  function syncAudioParams() {
    if (!ctx) return;
    const now = ctx.currentTime;

    const localSynthOn = useLocalWebSynth();
    const fpgaAudioOn = useFpgaPcmAudio();

    synthBus.gain.setTargetAtTime(localSynthOn ? ui.synthVol : 0.0, now, 0.015);
    fpgaBusGain.gain.setTargetAtTime(fpgaAudioOn ? ui.synthVol * 1.1 : 0.0, now, 0.015);

    // Optional 4x12 Cab Sim smoothing on FPGA hardware distortion output
    const fpgaUseCab = ui.pedalEngaged && ui.cabSimOn;
    fpgaCabInGain.gain.setTargetAtTime(fpgaUseCab ? 1.18 : 0.0, now, 0.012);
    fpgaDirectGain.gain.setTargetAtTime(fpgaUseCab ? 0.0 : 1.0, now, 0.012);

    chorusWet.gain.setTargetAtTime(localSynthOn && ui.chorusOn ? 0.48 : 0.0, now, 0.02);
    delaySend.gain.setTargetAtTime(ui.delayOn ? 0.34 : 0.0, now, 0.02);

    // Local WebAudio Distortion Pedal Routing (for WebAudio mode & PC Line-In)
    shaperNode.curve = makeDistortionCurve(ui.distMode, ui.drive);
    wetToneLP.frequency.setTargetAtTime(toneNormToHz(ui.tone), now, 0.015);

    const outTrim = 0.25 + ui.pedalOut * 1.15;
    if (ui.pedalEngaged) {
      dryGain.gain.setTargetAtTime((1 - ui.mix) * 0.95, now, 0.012);
      wetOutGain.gain.setTargetAtTime(ui.mix * outTrim, now, 0.012);
    } else {
      dryGain.gain.setTargetAtTime(1.0, now, 0.012);
      wetOutGain.gain.setTargetAtTime(0.0, now, 0.012);
    }

    cabPathGain.gain.setTargetAtTime(ui.cabSimOn ? 1.15 : 0.0, now, 0.012);
    bypassCabGain.gain.setTargetAtTime(ui.cabSimOn ? 0.0 : 0.85, now, 0.012);

    // Update live held local WebAudio voices
    const cutHz = cutoffNormToHz(ui.cutoff);
    const qVal = 0.7 + ui.reso * 15.0;
    for (const v of activeVoices.values()) {
      v.filter.frequency.setTargetAtTime(cutHz, now, 0.015);
      v.filter.Q.setTargetAtTime(qVal, now, 0.015);
      const detuneSpread = 4 + ui.timbre * 34;
      v.osc2.detune.setTargetAtTime(detuneSpread, now, 0.02);
      v.osc1.detune.setTargetAtTime(-detuneSpread * 0.4, now, 0.02);
      if (v.fmGain) {
        const p = SYNTH_PRESETS[ui.presetIdx];
        const fmAmt = p.fmAmount > 0 ? 60 + ui.timbre * 750 : ui.timbre > 0.75 ? (ui.timbre - 0.75) * 320 : 0;
        v.fmGain.gain.setTargetAtTime(fmAmt, now, 0.02);
      }
    }
  }

  // Send complete Synth + FPGA Hardware Distortion state to Spartan-6
  function syncAllFpgaParams() {
    const modeIdx = Math.max(0, DIST_MODES.indexOf(ui.distMode));
    const fxFlags = (ui.chorusOn ? 1 : 0) | (ui.delayOn ? 2 : 0);
    sendFpgaMidi([0xc0, ui.presetIdx]);
    sendFpgaMidi([0xb0, 70, Math.round(ui.cutoff * 127)]);
    sendFpgaMidi([0xb0, 71, Math.round(ui.reso * 127)]);
    sendFpgaMidi([0xb0, 72, Math.round(ui.timbre * 127)]);
    sendFpgaMidi([0xb0, 73, Math.round(ui.attack * 127)]);
    sendFpgaMidi([0xb0, 74, Math.round(ui.decay * 127)]);
    sendFpgaMidi([0xb0, 75, Math.round(ui.release * 127)]);
    sendFpgaMidi([0xb0, 76, Math.round(ui.drive * 127)]);
    sendFpgaMidi([0xb0, 77, Math.round(ui.mix * 127)]);
    sendFpgaMidi([0xb0, 78, Math.round(ui.tone * 127)]);
    sendFpgaMidi([0xb0, 80, modeIdx]);
    sendFpgaMidi([0xb0, 79, ui.pedalEngaged ? 127 : 0]);
    sendFpgaMidi([0xb0, 82, fxFlags]);
    sendFpgaMidi([0xb0, 83, Math.round(ui.pedalOut * 127)]);
    syncFpgaRigFlags();
  }

  function syncFpgaRigFlags() {
    const flags = (ui.keyMode === "split" ? 1 : 0)
                | (ui.playing ? 2 : 0)
                | (ui.recording ? 4 : 0)
                | (ui.extAudioOn ? 8 : 0);
    sendFpgaMidi([0xb0, 84, flags]);
  }

  function sendFpgaMidi(bytes) {
    sendWs({ type: "papilio_midi", bytes });
  }

  // ---------------------------------------------------------------------------
  // 5. Polyphonic Synth Voice & Drum Triggers (Routes to Spartan-6 and/or WebAudio)
  // ---------------------------------------------------------------------------
  function playNoteUnified(note, velocity = 100, sendToFpga = true) {
    if (sendToFpga && useFpgaPcmAudio()) {
      sendFpgaMidi([0x90, note & 0x7f, velocity & 0x7f]);
    }
    if (useLocalWebSynth()) {
      triggerSynthVoice(note, velocity);
    }
  }

  function stopNoteUnified(note, sendToFpga = true) {
    if (sendToFpga && useFpgaPcmAudio()) {
      sendFpgaMidi([0x80, note & 0x7f, 0]);
    }
    releaseSynthVoice(note);
  }

  function playDrumUnified(padIdx, velocity = 110, sendToFpga = true) {
    if (sendToFpga && useFpgaPcmAudio()) {
      sendFpgaMidi([0x99, (36 + padIdx) & 0x7f, velocity & 0x7f]); // Ch 10 drum trigger on Spartan-6
    }
    if (useLocalWebSynth()) {
      triggerDrumHit(padIdx, velocity);
    }
  }

  function triggerSynthVoice(note, velocity = 100) {
    if (!ctx) return;
    if (activeVoices.has(note)) releaseSynthVoice(note, true);
    if (activeVoices.size >= MAX_VOICES) {
      const oldestKey = activeVoices.keys().next().value;
      releaseSynthVoice(oldestKey, true);
    }

    const p = SYNTH_PRESETS[ui.presetIdx];
    const now = ctx.currentTime;
    const baseHz = midiToHz(note + ui.pitchBendSemis);
    const velGain = 0.14 + (velocity / 127) * 0.24;

    const osc1 = ctx.createOscillator();
    const osc2 = ctx.createOscillator();
    const subOsc = ctx.createOscillator();
    osc1.type = p.osc1;
    osc2.type = p.osc2;
    subOsc.type = "sine";

    osc1.frequency.setValueAtTime(baseHz, now);
    osc2.frequency.setValueAtTime(baseHz, now);
    subOsc.frequency.setValueAtTime(baseHz * 0.5, now);

    const detuneSpread = 4 + ui.timbre * 34;
    osc1.detune.setValueAtTime(-detuneSpread * 0.4, now);
    osc2.detune.setValueAtTime(detuneSpread, now);

    const fmOsc = ctx.createOscillator();
    fmOsc.type = "sine";
    fmOsc.frequency.setValueAtTime(baseHz * 2.0, now);
    const fmGain = ctx.createGain();
    const fmAmt = p.fmAmount > 0 ? 60 + ui.timbre * 750 : 0;
    fmGain.gain.setValueAtTime(fmAmt, now);
    fmOsc.connect(fmGain);
    fmGain.connect(osc1.frequency);

    const g1 = ctx.createGain();
    const g2 = ctx.createGain();
    const gSub = ctx.createGain();
    g1.gain.value = 0.55;
    g2.gain.value = 0.48;
    gSub.gain.value = p.subLevel;

    const filter = ctx.createBiquadFilter();
    filter.type = "lowpass";
    const cutHz = cutoffNormToHz(ui.cutoff);
    const envPeakHz = Math.min(18000, cutHz * (1.25 + ui.decay * 2.2));
    filter.Q.setValueAtTime(0.7 + ui.reso * 15.0, now);

    const atkSec = 0.003 + Math.pow(ui.attack, 2) * 1.2;
    const decSec = 0.06 + ui.decay * 1.1;
    const susLevel = 0.25 + ui.decay * 0.72;

    filter.frequency.setValueAtTime(cutHz * 0.65, now);
    filter.frequency.linearRampToValueAtTime(envPeakHz, now + atkSec);
    filter.frequency.exponentialRampToValueAtTime(Math.max(60, cutHz), now + atkSec + decSec);

    const env = ctx.createGain();
    env.gain.setValueAtTime(0.0001, now);
    env.gain.linearRampToValueAtTime(velGain, now + atkSec);
    env.gain.linearRampToValueAtTime(velGain * susLevel, now + atkSec + decSec);

    osc1.connect(g1).connect(filter);
    osc2.connect(g2).connect(filter);
    subOsc.connect(gSub).connect(filter);
    filter.connect(env).connect(synthBus);

    osc1.start(now);
    osc2.start(now);
    subOsc.start(now);
    fmOsc.start(now);

    activeVoices.set(note, { note, osc1, osc2, subOsc, fmOsc, fmGain, filter, env });
  }

  function releaseSynthVoice(note, fast = false) {
    const v = activeVoices.get(note);
    if (!v || !ctx) return;
    activeVoices.delete(note);

    const now = ctx.currentTime;
    const relSec = fast ? 0.025 : 0.03 + Math.pow(ui.release, 2) * 1.8;
    try {
      v.env.gain.cancelScheduledValues(now);
      v.env.gain.setValueAtTime(Math.max(0.0001, v.env.gain.value), now);
      v.env.gain.exponentialRampToValueAtTime(0.0001, now + relSec);
      const stopAt = now + relSec + 0.03;
      v.osc1.stop(stopAt);
      v.osc2.stop(stopAt);
      v.subOsc.stop(stopAt);
      v.fmOsc.stop(stopAt);
    } catch (_) {}
  }

  function triggerDrumHit(kind, velocity = 110) {
    if (!ctx) return;
    const now = ctx.currentTime;
    const vel = Math.max(0.2, velocity / 127);

    if (kind === 0) {
      const osc = ctx.createOscillator();
      const g = ctx.createGain();
      osc.type = "sine";
      osc.frequency.setValueAtTime(155, now);
      osc.frequency.exponentialRampToValueAtTime(42, now + 0.09);
      osc.frequency.exponentialRampToValueAtTime(31, now + 0.32);
      g.gain.setValueAtTime(0.95 * vel, now);
      g.gain.exponentialRampToValueAtTime(0.001, now + 0.35);
      osc.connect(g).connect(drumBus);
      osc.start(now);
      osc.stop(now + 0.37);
    } else if (kind === 1) {
      const osc = ctx.createOscillator();
      const og = ctx.createGain();
      osc.type = "triangle";
      osc.frequency.setValueAtTime(210, now);
      osc.frequency.exponentialRampToValueAtTime(115, now + 0.08);
      og.gain.setValueAtTime(0.45 * vel, now);
      og.gain.exponentialRampToValueAtTime(0.001, now + 0.12);
      osc.connect(og).connect(drumBus);
      osc.start(now);
      osc.stop(now + 0.14);
      playNoiseBurst(0.18, 1200, "highpass", 0.55 * vel);
    } else if (kind === 2) {
      playNoiseBurst(0.055, 6800, "highpass", 0.38 * vel);
    } else {
      playNoiseBurst(0.15, 1600, "bandpass", 0.5 * vel);
    }
  }

  function playNoiseBurst(durSec, freqHz, filterType, gainAmt) {
    if (!ctx) return;
    const now = ctx.currentTime;
    const len = Math.floor(ctx.sampleRate * durSec);
    const buf = ctx.createBuffer(1, len, ctx.sampleRate);
    const data = buf.getChannelData(0);
    for (let i = 0; i < len; i++) data[i] = Math.random() * 2 - 1;
    const src = ctx.createBufferSource();
    src.buffer = buf;
    const flt = ctx.createBiquadFilter();
    flt.type = filterType;
    flt.frequency.value = freqHz;
    const g = ctx.createGain();
    g.gain.setValueAtTime(gainAmt, now);
    g.gain.exponentialRampToValueAtTime(0.001, now + durSec);
    src.connect(flt).connect(g).connect(drumBus);
    src.start(now);
  }

  function playMetronomeClick(accent) {
    if (!ctx || !ui.metroOn) return;
    const now = ctx.currentTime;
    const osc = ctx.createOscillator();
    const g = ctx.createGain();
    osc.type = "triangle";
    osc.frequency.value = accent ? 1320 : 880;
    g.gain.setValueAtTime(accent ? 0.22 : 0.12, now);
    g.gain.exponentialRampToValueAtTime(0.001, now + 0.045);
    osc.connect(g).connect(drumBus);
    osc.start(now);
    osc.stop(now + 0.05);
  }

  // ---------------------------------------------------------------------------
  // 6. External PC Guitar / Saffire 6 / Line-In Input (HTTPS Secure-Context Aware)
  // ---------------------------------------------------------------------------
  let selectedAudioDeviceId = "";

  async function refreshAudioInputDevices() {
    if (!navigator.mediaDevices || !navigator.mediaDevices.enumerateDevices) return;
    try {
      const devs = await navigator.mediaDevices.enumerateDevices();
      const inputs = devs.filter((d) => d.kind === "audioinput");
      const sel = document.getElementById("selAudioInput");
      if (!sel || inputs.length === 0) return;
      sel.innerHTML = "";
      inputs.forEach((d, idx) => {
        const opt = document.createElement("option");
        opt.value = d.deviceId;
        opt.textContent = d.label || `Audio Input ${idx + 1}`;
        if (!selectedAudioDeviceId && /saffire|focusrite|line|guitar|usb|asio/i.test(opt.textContent)) {
          selectedAudioDeviceId = d.deviceId;
        }
        sel.appendChild(opt);
      });
      if (selectedAudioDeviceId) sel.value = selectedAudioDeviceId;
      sel.style.display = "inline-block";
    } catch (_) {}
  }

  async function connectExternalAudioDevice(deviceId = "") {
    if (extSourceNode) {
      try { extSourceNode.disconnect(); } catch (_) {}
      extSourceNode = null;
    }
    if (extStream) {
      extStream.getTracks().forEach((t) => t.stop());
      extStream = null;
    }

    const audioConstraints = {
      echoCancellation: false,
      noiseSuppression: false,
      autoGainControl: false,
      channelCount: { ideal: 2 },
      latency: 0,
    };
    if (deviceId) {
      audioConstraints.deviceId = { exact: deviceId };
    }

    extStream = await navigator.mediaDevices.getUserMedia({ audio: audioConstraints });
    await refreshAudioInputDevices();
    extSourceNode = ctx.createMediaStreamSource(extStream);
    extSourceNode.connect(prePedalBus);
    ui.extAudioOn = true;
    if (!ui.pedalEngaged) togglePedal(true);
    const trackLabel = (extStream.getAudioTracks()[0] && extStream.getAudioTracks()[0].label) || "PC Line-In";
    logMidi(`Guitar / Line-In LIVE (${trackLabel}) -> PAPEDAL DRIVE!`);
    updateTopPills();
  }

  async function toggleExternalAudioInput() {
    // Browsers hide `navigator.mediaDevices` on plain LAN HTTP (`http://192.168.x.x`).
    // Automatically jump to the Pi 4's built-in HTTPS listener (:8443) so getUserMedia unlocks!
    if (!navigator.mediaDevices || !navigator.mediaDevices.getUserMedia) {
      const httpsPort = ui.httpsPort || 8443;
      const httpsUrl = `https://${location.hostname}:${httpsPort}/?linein=1`;
      logMidi(`Browser requires HTTPS for Guitar/Line-In — redirecting to ${httpsUrl} ...`);
      window.location.href = httpsUrl;
      return;
    }

    await initAudioEngine();
    if (ui.extAudioOn) {
      if (extSourceNode) {
        try { extSourceNode.disconnect(); } catch (_) {}
        extSourceNode = null;
      }
      if (extStream) {
        extStream.getTracks().forEach((t) => t.stop());
        extStream = null;
      }
      ui.extAudioOn = false;
      document.getElementById("selAudioInput").style.display = "none";
      logMidi("PC Guitar / Line-In muted.");
      updateTopPills();
      return;
    }

    try {
      await connectExternalAudioDevice(selectedAudioDeviceId);
    } catch (err) {
      logMidi("Audio input error: " + err.message);
      updateTopPills();
    }
  }

  // ---------------------------------------------------------------------------
  // 7. MIDI Handling, Split-Zone Key-Group Swapping & Looper Recording
  // ---------------------------------------------------------------------------
  let ws = null;
  const activeKeyEls = new Map();

  function logMidi(msg) {
    const el = document.getElementById("lastMidiReadout");
    if (el) el.textContent = msg;
  }

  function noteName(n) {
    const names = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"];
    return names[n % 12] + (Math.floor(n / 12) - 1);
  }

  function flashPad(idx) {
    const btn = document.querySelector(`.pad-btn[data-pad="${idx}"]`);
    if (!btn) return;
    btn.classList.add("hit");
    setTimeout(() => btn.classList.remove("hit"), 150);
  }

  function highlightPianoKey(note, on) {
    const el = activeKeyEls.get(note);
    if (el) el.classList.toggle("active", on);
  }

  function handlePadAction(padIdx, velocity = 110, alreadyOnFpga = false) {
    flashPad(padIdx);
    if (padIdx <= 3) {
      playDrumUnified(padIdx, velocity, !alreadyOnFpga);
      recordLooperEvent({ kind: "drum", pad: padIdx, vel: velocity });
      logMidi(`PAD ${padIdx + 1} -> Drum (${["Kick", "Snare", "Hat", "Clap"][padIdx]}) [${effectiveEngine().toUpperCase()}]`);
    } else if (padIdx === 4) {
      togglePedal();
    } else if (padIdx === 5) {
      const nextIdx = (DIST_MODES.indexOf(ui.distMode) + 1) % DIST_MODES.length;
      setDistMode(DIST_MODES[nextIdx], true);
    } else if (padIdx === 6) {
      toggleLooperRecord();
    } else if (padIdx === 7) {
      setKeyMode(ui.keyMode === "capture" ? "split" : "capture");
    }
  }

  function handleIncomingMidi(bytes, fromSource = "mpk") {
    if (!bytes || bytes.length < 2) return;
    if (!ctx) initAudioEngine();

    // When `fromSource === "mpk"` and `ui.hwMirror` is true, server.py ALREADY sent raw bytes directly
    // to `/dev/papilio-tty` with <1 ms latency! When `ui.hwMirror` is false (e.g. Split Mode or UI/QWERTY),
    // the browser forwards playable post-split notes/CCs to the Spartan-6 over WebSocket.
    const alreadySentToFpga = fromSource === "mpk" && ui.hwMirror;

    const status = bytes[0];
    const type = status & 0xf0;
    const ch = (status & 0x0f) + 1;
    const d1 = bytes[1];
    const d2 = bytes.length > 2 ? bytes[2] : 0;

    // 1. Note On
    if (type === 0x90 && d2 > 0) {
      if (ui.learningBase && ch !== 10) {
        ui.splitBaseNote = d1;
        ui.learningBase = false;
        const sel = document.getElementById("selSplitBase");
        if ([36, 48, 60].includes(d1)) sel.value = String(d1);
        document.getElementById("btnLearnBase").classList.remove("arm-on");
        renderKeyboard();
        logMidi(`Aligned Split Lowest Key -> ${noteName(d1)} (MIDI ${d1})`);
        return;
      }

      if (ch === 10) {
        const padIdx = (d1 - 36) & 7;
        // Pads 5..8 are UI/FPGA control pads — only Pads 1..4 are drums
        handlePadAction(padIdx, d2, padIdx <= 3 && alreadySentToFpga);
        return;
      }

      highlightPianoKey(d1, true);

      if (ui.keyMode === "split") {
        const rel = d1 - ui.splitBaseNote;
        if (rel >= 0 && rel < 12 && SPLIT_KEY_ACTIONS[rel]) {
          const act = SPLIT_KEY_ACTIONS[rel];
          act.fn();
          logMidi(`SPLIT KEY ${noteName(d1)} -> ${act.label}`);
          return;
        }
      }

      logMidi(`NOTE ON  ${noteName(d1)} (${d1}) vel=${d2} [${effectiveEngine().toUpperCase()}]`);
      if (ui.arpOn) {
        if (!ui.heldNotes.includes(d1)) {
          ui.heldNotes.push(d1);
          ui.heldNotes.sort((a, b) => a - b);
        }
      } else {
        playNoteUnified(d1, d2, !alreadySentToFpga);
        recordLooperNoteOn(d1, d2);
      }
      return;
    }

    // 2. Note Off
    if (type === 0x80 || (type === 0x90 && d2 === 0)) {
      if (ch === 10) return;
      highlightPianoKey(d1, false);
      ui.heldNotes = ui.heldNotes.filter((n) => n !== d1);
      if (!ui.arpOn) {
        stopNoteUnified(d1, !alreadySentToFpga);
        recordLooperNoteOff(d1);
      }
      return;
    }

    // 3. Control Change (MPK mini 3 Q-Link Knobs K1..K8 = CC 70..77 or CC 1..8)
    if (type === 0xb0) {
      const norm = d2 / 127;
      if (d1 === 70 || d1 === 1) {
        setSlider("slCutoff", norm, !alreadySentToFpga);
        logMidi(`KNOB K1 (CC${d1}) -> Filter Cutoff ${document.getElementById("valCutoff").textContent}`);
      } else if (d1 === 71 || d1 === 2) {
        setSlider("slReso", norm, !alreadySentToFpga);
        logMidi(`KNOB K2 (CC${d1}) -> Resonance ${Math.round(norm * 100)}%`);
      } else if (d1 === 72 || d1 === 3) {
        setSlider("slTimbre", norm, !alreadySentToFpga);
        logMidi(`KNOB K3 (CC${d1}) -> Timbre/PWM/Detune ${Math.round(norm * 100)}%`);
      } else if (d1 === 73 || d1 === 4) {
        setSlider("slAttack", norm, !alreadySentToFpga);
        logMidi(`KNOB K4 (CC${d1}) -> Attack`);
      } else if (d1 === 74 || d1 === 5) {
        setSlider("slDecay", norm, !alreadySentToFpga);
        logMidi(`KNOB K5 (CC${d1}) -> Decay/Sustain`);
      } else if (d1 === 75 || d1 === 6) {
        setSlider("slRelease", norm, !alreadySentToFpga);
        logMidi(`KNOB K6 (CC${d1}) -> Release`);
      } else if (d1 === 76 || d1 === 7) {
        setSlider("slDrive", norm, !alreadySentToFpga);
        logMidi(`KNOB K7 (CC${d1}) -> FPGA Pedal Drive ${Math.round(norm * 100)}%`);
      } else if (d1 === 77 || d1 === 8) {
        setSlider("slMix", norm, !alreadySentToFpga);
        logMidi(`KNOB K8 (CC${d1}) -> FPGA Wet/Dry Mix ${Math.round(norm * 100)}%`);
      }
      return;
    }

    // 4. Program Change
    if (type === 0xc0) {
      loadPreset(d1 % SYNTH_PRESETS.length, !alreadySentToFpga);
      logMidi(`PROGRAM CHANGE -> ${SYNTH_PRESETS[ui.presetIdx].name}`);
      return;
    }

    // 5. Pitch Bend
    if (type === 0xe0) {
      if (!alreadySentToFpga && useFpgaPcmAudio()) {
        sendFpgaMidi([0xe0, d1 & 0x7f, d2 & 0x7f]);
      }
      const bend14 = ((d2 << 7) | d1) - 8192;
      ui.pitchBendSemis = (bend14 / 8192) * 2.0;
      if (ctx) {
        const now = ctx.currentTime;
        for (const v of activeVoices.values()) {
          const hz = midiToHz(v.note + ui.pitchBendSemis);
          v.osc1.frequency.setTargetAtTime(hz, now, 0.01);
          v.osc2.frequency.setTargetAtTime(hz, now, 0.01);
          v.subOsc.frequency.setTargetAtTime(hz * 0.5, now, 0.01);
        }
      }
    }
  }

  // ---------------------------------------------------------------------------
  // 8. 4-Track DAW Looper & Arpeggiator (Drives Spartan-6 FPGA + WebAudio!)
  // ---------------------------------------------------------------------------
  function loopDurationSec() {
    return (60 / ui.bpm) * 4 * ui.bars;
  }

  function currentLoopOffset() {
    if (!ctx) return 0;
    const dur = loopDurationSec();
    if (!ui.playing) {
      ui.playing = true;
      ui.loopStartTime = ctx.currentTime;
      updateTransportUI();
    }
    return (((ctx.currentTime - ui.loopStartTime) % dur) + dur) % dur;
  }

  function recordLooperNoteOn(note, vel) {
    if (!ui.recording) return;
    const trk = ui.tracks[ui.armedTrack];
    trk.activeNotes.set(note, { tOn: currentLoopOffset(), vel, dist: ui.pedalEngaged });
  }

  function recordLooperNoteOff(note) {
    if (!ui.recording) return;
    const trk = ui.tracks[ui.armedTrack];
    const startInfo = trk.activeNotes.get(note);
    if (!startInfo) return;
    trk.activeNotes.delete(note);
    const dur = loopDurationSec();
    let len = currentLoopOffset() - startInfo.tOn;
    if (len <= 0.03) len += dur;
    len = Math.min(dur * 0.95, Math.max(0.06, len));
    trk.events.push({ kind: "note", note, vel: startInfo.vel, tOn: startInfo.tOn, dur: len, dist: startInfo.dist });
    renderTracks();
  }

  function recordLooperEvent(ev) {
    if (!ui.recording) return;
    const trk = ui.tracks[3];
    trk.events.push({ ...ev, tOn: currentLoopOffset(), dur: 0.08 });
    renderTracks();
  }

  let prevLoopPhase = 0;

  function tickSequencer() {
    // Detect FPGA stream timeout cleanly if board resets
    if (ui.fpgaStreaming && performance.now() - ui.fpgaLastPacketAt > 1200) {
      ui.fpgaStreaming = false;
      syncAudioParams();
      updateTopPills();
    }

    if (ctx) {
      const now = ctx.currentTime;

      // Arpeggiator (1/16th notes -> plays Spartan-6 FPGA + WebAudio!)
      if (ui.arpOn) {
        const stepSec = 60 / ui.bpm / 4;
        if (ui.heldNotes.length > 0 && now - ui.lastArpStepTime >= stepSec) {
          ui.lastArpStepTime = now;
          if (ui.arpCurrentNote !== null) stopNoteUnified(ui.arpCurrentNote, true);
          ui.arpIdx = ui.arpIdx % ui.heldNotes.length;
          const nextNote = ui.heldNotes[ui.arpIdx++];
          ui.arpCurrentNote = nextNote;
          playNoteUnified(nextNote, 108, true);
          recordLooperNoteOn(nextNote, 108);
          setTimeout(() => recordLooperNoteOff(nextNote), stepSec * 750);
        } else if (ui.heldNotes.length === 0 && ui.arpCurrentNote !== null) {
          stopNoteUnified(ui.arpCurrentNote, true);
          ui.arpCurrentNote = null;
        }
      }

      // DAW 4-Track Loop Playback -> plays through live Spartan-6 FPGA & WebAudio!
      if (ui.playing) {
        const dur = loopDurationSec();
        const elapsed = now - ui.loopStartTime;
        const pos = ((elapsed % dur) + dur) % dur;
        const phase = pos / dur;

        const beatIdx = Math.floor((pos / dur) * (4 * ui.bars));
        if (beatIdx !== ui.lastLoopBeat) {
          ui.lastLoopBeat = beatIdx;
          playMetronomeClick(beatIdx % 4 === 0);
        }

        for (const trk of ui.tracks) {
          if (trk.muted) continue;
          for (const ev of trk.events) {
            const evPhase = ev.tOn / dur;
            const crossed =
              phase >= prevLoopPhase
                ? evPhase >= prevLoopPhase && evPhase < phase
                : evPhase >= prevLoopPhase || evPhase < phase;
            if (crossed) {
              if (ev.kind === "drum") {
                playDrumUnified(ev.pad, ev.vel, true);
              } else if (ev.kind === "note") {
                playNoteUnified(ev.note, ev.vel, true);
                setTimeout(() => stopNoteUnified(ev.note, true), ev.dur * 1000);
              }
            }
          }
        }

        prevLoopPhase = phase;
        document.querySelectorAll(".track-playhead").forEach((ph) => {
          ph.style.left = `${(phase * 100).toFixed(2)}%`;
        });
      }
    }

    drawOscilloscope();
    requestAnimationFrame(tickSequencer);
  }

  // ---------------------------------------------------------------------------
  // 9. Real-Time Oscilloscope + Spectrum Visualizer & WAV Export
  // ---------------------------------------------------------------------------
  function drawOscilloscope() {
    const canvas = document.getElementById("scopeCanvas");
    if (!canvas) return;
    const g = canvas.getContext("2d");
    const w = canvas.width;
    const h = canvas.height;

    g.fillStyle = "#070a0f";
    g.fillRect(0, 0, w, h);

    g.strokeStyle = "#141c2b";
    g.lineWidth = 1;
    g.beginPath();
    g.moveTo(0, h / 2);
    g.lineTo(w, h / 2);
    g.stroke();

    if (!analyser) return;

    const freqBins = new Uint8Array(analyser.frequencyBinCount);
    analyser.getByteFrequencyData(freqBins);
    const barCount = 48;
    const barW = w / barCount;
    for (let i = 0; i < barCount; i++) {
      const idx = Math.floor(Math.pow(i / barCount, 1.7) * 380);
      const val = freqBins[idx] / 255;
      const bh = val * (h * 0.78);
      g.fillStyle = ui.pedalEngaged
        ? `rgba(245, 158, 11, ${0.15 + val * 0.35})`
        : `rgba(34, 211, 238, ${0.14 + val * 0.32})`;
      g.fillRect(i * barW, h - bh, barW - 2, bh);
    }

    const wave = new Uint8Array(analyser.fftSize);
    analyser.getByteTimeDomainData(wave);
    g.strokeStyle = ui.pedalEngaged ? "#fbbf24" : "#22d3ee";
    g.lineWidth = 2;
    g.beginPath();
    const slice = w / wave.length;
    for (let i = 0; i < wave.length; i++) {
      const y = (wave[i] / 128.0) * (h / 2);
      if (i === 0) g.moveTo(0, y);
      else g.lineTo(i * slice, y);
    }
    g.stroke();
  }

  function stopAndSaveWav() {
    ui.wavRecording = false;
    const btn = document.getElementById("btnWavRec");
    btn.classList.remove("active");
    btn.textContent = "REC WAV";
    exportWavBlob();
  }

  function exportWavBlob() {
    if (!ctx || ui.wavBuffersL.length === 0) return;
    const totalSamples = ui.wavBuffersL.reduce((acc, b) => acc + b.length, 0);
    const numCh = 2;
    const sr = ctx.sampleRate;
    const byteLen = 44 + totalSamples * numCh * 2;
    const ab = new ArrayBuffer(byteLen);
    const dv = new DataView(ab);

    const writeStr = (off, s) => {
      for (let i = 0; i < s.length; i++) dv.setUint8(off + i, s.charCodeAt(i));
    };

    writeStr(0, "RIFF");
    dv.setUint32(4, byteLen - 8, true);
    writeStr(8, "WAVE");
    writeStr(12, "fmt ");
    dv.setUint32(16, 16, true);
    dv.setUint16(20, 1, true);
    dv.setUint16(22, numCh, true);
    dv.setUint32(24, sr, true);
    dv.setUint32(28, sr * numCh * 2, true);
    dv.setUint16(32, numCh * 2, true);
    dv.setUint16(34, 16, true);
    writeStr(36, "data");
    dv.setUint32(40, totalSamples * numCh * 2, true);

    let offset = 44;
    for (let b = 0; b < ui.wavBuffersL.length; b++) {
      const l = ui.wavBuffersL[b];
      const r = ui.wavBuffersR[b];
      for (let i = 0; i < l.length; i++) {
        const sl = Math.max(-1, Math.min(1, l[i]));
        const srVal = Math.max(-1, Math.min(1, r[i]));
        dv.setInt16(offset, sl < 0 ? sl * 0x8000 : sl * 0x7fff, true);
        dv.setInt16(offset + 2, srVal < 0 ? srVal * 0x8000 : srVal * 0x7fff, true);
        offset += 4;
      }
    }

    ui.wavBuffersL = [];
    ui.wavBuffersR = [];

    const blob = new Blob([ab], { type: "audio/wav" });
    const url = URL.createObjectURL(blob);
    const a = document.createElement("a");
    a.href = url;
    a.download = `papedal_fpga_pcm_${Date.now()}.wav`;
    a.click();
    URL.revokeObjectURL(url);
  }

  // ---------------------------------------------------------------------------
  // 10. UI Controls, Keyboard Dock & WebSocket Binary+JSON Stream
  // ---------------------------------------------------------------------------
  function togglePedal(forceVal) {
    ui.lastLocalPedalEditAt = performance.now();
    ui.pedalEngaged = typeof forceVal === "boolean" ? forceVal : !ui.pedalEngaged;
    document.getElementById("pedalPanel").classList.toggle("engaged", ui.pedalEngaged);
    document.getElementById("pedalLed").classList.toggle("on", ui.pedalEngaged);
    document.getElementById("pedalStateText").textContent = ui.pedalEngaged
      ? `ENGAGED · ${ui.distMode.toUpperCase()}`
      : "BYPASSED";
    syncAudioParams();
    sendFpgaMidi([0xb0, 79, ui.pedalEngaged ? 127 : 0]);
    logMidi(`FPGA + DAW DRIVE -> ${ui.pedalEngaged ? "ENGAGED (" + ui.distMode + ")" : "BYPASSED"}`);
  }

  function setDistMode(mode, autoEngage = false) {
    ui.lastLocalPedalEditAt = performance.now();
    ui.distMode = mode;
    const modeIdx = Math.max(0, DIST_MODES.indexOf(mode));
    document.querySelectorAll("#circuitSelector .c-btn").forEach((b) => {
      b.classList.toggle("active", b.dataset.mode === mode);
    });
    sendFpgaMidi([0xb0, 80, modeIdx]);
    if (autoEngage && !ui.pedalEngaged) {
      togglePedal(true);
    } else {
      document.getElementById("pedalStateText").textContent = ui.pedalEngaged
        ? `ENGAGED · ${ui.distMode.toUpperCase()}`
        : "BYPASSED";
      syncAudioParams();
    }
  }

  function toggleCabSim() {
    ui.cabSimOn = !ui.cabSimOn;
    document.getElementById("chkCabSim").checked = ui.cabSimOn;
    syncAudioParams();
    logMidi(`4x12 Cabinet Sim -> ${ui.cabSimOn ? "ON" : "OFF (raw FPGA fuzz)"}`);
  }

  function loadPreset(idx, sendToFpga = true) {
    ui.presetIdx = idx;
    const p = SYNTH_PRESETS[idx];
    document.getElementById("selPreset").value = String(idx);
    document.querySelectorAll("#presetPills .p-pill").forEach((b) => {
      b.classList.toggle("active", Number(b.dataset.preset) === idx);
    });
    setSlider("slCutoff", p.cutoff, false);
    setSlider("slReso", p.reso, false);
    setSlider("slTimbre", p.timbre, false);
    setSlider("slAttack", p.attack, false);
    setSlider("slDecay", p.decay, false);
    setSlider("slRelease", p.release, false);
    ui.chorusOn = p.chorus;
    document.getElementById("chkChorus").checked = p.chorus;
    syncAudioParams();

    if (sendToFpga) {
      sendFpgaMidi([0xc0, idx]);
      sendFpgaMidi([0xb0, 82, (ui.chorusOn ? 1 : 0) | (ui.delayOn ? 2 : 0)]);
    }
  }

  function setKeyMode(mode) {
    ui.keyMode = mode;
    document.getElementById("btnModeCapture").classList.toggle("active", mode === "capture");
    document.getElementById("btnModeSplit").classList.toggle("active", mode === "split");

    // In Split Mode, pause raw server-side MPK mirror so the lower 12 stompbox keys don't sound bass notes
    // on the Spartan-6; playable upper keys are forwarded directly by the browser!
    if (mode === "split" && ui.hwMirror) {
      setHardwareMirror(false);
    } else if (mode === "capture" && !ui.hwMirror) {
      setHardwareMirror(true);
    }
    syncFpgaRigFlags();
    renderKeyboard();
    logMidi(
      mode === "capture"
        ? "MODE: SYNTH CAPTURE (All 25 MPK keys play Spartan-6 FPGA + DAW)"
        : "MODE: PEDALBOARD SPLIT (Low 12 keys swap FPGA Distortion/Presets; top 13 keys play synth)"
    );
  }

  function toggleLooperRecord() {
    initAudioEngine();
    ui.recording = !ui.recording;
    if (ui.recording && !ui.playing) {
      ui.playing = true;
      ui.loopStartTime = ctx ? ctx.currentTime : 0;
    }
    updateTransportUI();
    logMidi(ui.recording ? `RECORDING into ${ui.tracks[ui.armedTrack].name}` : "Loop Capture stopped (playing)");
  }

  function updateTransportUI() {
    syncFpgaRigFlags();
    document.getElementById("btnPlay").classList.toggle("active", ui.playing);
    document.getElementById("btnPlay").innerHTML = ui.playing ? "&#9632; STOP" : "&#9654; PLAY";
    document.getElementById("btnRec").classList.toggle("active", ui.recording);
    document.getElementById("btnMetro").classList.toggle("active", ui.metroOn);
  }

  function setSlider(id, val, notifyFpga = true) {
    const el = document.getElementById(id);
    if (!el) return;
    el.value = String(val);
    el.dataset.skipFpga = notifyFpga ? "0" : "1";
    el.dispatchEvent(new Event("input"));
    el.dataset.skipFpga = "0";
  }

  function renderTracks() {
    const wrap = document.getElementById("tracksList");
    const dur = loopDurationSec();
    wrap.innerHTML = "";
    ui.tracks.forEach((t, idx) => {
      const row = document.createElement("div");
      row.className = "track-row" + (ui.armedTrack === idx ? " armed" : "");

      const meta = document.createElement("div");
      meta.className = "track-meta";
      meta.innerHTML = `<span class="track-name">${t.name}</span><span class="track-sub">${t.events.length} notes</span>`;
      meta.onclick = () => {
        ui.armedTrack = idx;
        renderTracks();
      };

      const lane = document.createElement("div");
      lane.className = "track-lane";
      t.events.forEach((ev) => {
        const blip = document.createElement("div");
        blip.className = "track-note-blip" + (ev.dist ? " dist" : "");
        const leftPct = (ev.tOn / dur) * 100;
        const wPct = Math.max(2, ((ev.dur || 0.1) / dur) * 100);
        const yPct = ev.kind === "drum" ? 15 + (ev.pad || 0) * 18 : 80 - (((ev.note || 60) - 36) / 48) * 70;
        blip.style.left = `${leftPct}%`;
        blip.style.width = `${Math.min(100 - leftPct, wPct)}%`;
        blip.style.top = `${Math.max(8, Math.min(82, yPct))}%`;
        lane.appendChild(blip);
      });
      const ph = document.createElement("div");
      ph.className = "track-playhead";
      ph.style.left = "0%";
      lane.appendChild(ph);

      const btns = document.createElement("div");
      btns.className = "track-btns";

      const armBtn = document.createElement("button");
      armBtn.className = "mini-btn" + (ui.armedTrack === idx ? " arm-on" : "");
      armBtn.textContent = "ARM";
      armBtn.onclick = () => {
        ui.armedTrack = idx;
        renderTracks();
      };

      const muteBtn = document.createElement("button");
      muteBtn.className = "mini-btn" + (t.muted ? " mute-on" : "");
      muteBtn.textContent = "M";
      muteBtn.onclick = () => {
        t.muted = !t.muted;
        renderTracks();
      };

      const clrBtn = document.createElement("button");
      clrBtn.className = "mini-btn";
      clrBtn.textContent = "CLR";
      clrBtn.onclick = () => {
        t.events = [];
        renderTracks();
      };

      btns.append(armBtn, muteBtn, clrBtn);
      row.append(meta, lane, btns);
      wrap.appendChild(row);
    });
  }

  function renderKeyboard() {
    const wrap = document.getElementById("keysWrap");
    wrap.innerHTML = "";
    activeKeyEls.clear();

    const startNote = ui.splitBaseNote;
    const totalKeys = 25;
    const isBlack = (n) => [1, 3, 6, 8, 10].includes(n % 12);

    const whiteNotes = [];
    for (let i = 0; i < totalKeys; i++) {
      const n = startNote + i;
      if (!isBlack(n)) whiteNotes.push({ n, rel: i });
    }

    const whiteCount = whiteNotes.length;
    whiteNotes.forEach((wn) => {
      const el = document.createElement("div");
      el.className = "piano-white";
      const act = ui.keyMode === "split" ? SPLIT_KEY_ACTIONS[wn.rel] : null;
      if (act) el.classList.add(`zone-${act.zone}`);

      el.innerHTML =
        (act ? `<span class="key-badge">${act.badge}</span>` : "") +
        `<span class="key-note">${noteName(wn.n)}</span>`;

      bindMousePianoKey(el, wn.n);
      wrap.appendChild(el);
      activeKeyEls.set(wn.n, el);
    });

    let whiteIndexSoFar = 0;
    for (let i = 0; i < totalKeys; i++) {
      const n = startNote + i;
      if (!isBlack(n)) {
        whiteIndexSoFar++;
      } else {
        const el = document.createElement("div");
        el.className = "piano-black";
        const act = ui.keyMode === "split" ? SPLIT_KEY_ACTIONS[i] : null;
        if (act) el.classList.add(`zone-${act.zone}`);

        const wPct = 100 / whiteCount;
        el.style.width = `${(wPct * 0.64).toFixed(2)}%`;
        el.style.left = `${(whiteIndexSoFar * wPct - wPct * 0.32).toFixed(2)}%`;

        el.innerHTML =
          (act ? `<span class="key-badge">${act.badge}</span>` : "") +
          `<span class="key-note">${noteName(n)}</span>`;

        bindMousePianoKey(el, n);
        wrap.appendChild(el);
        activeKeyEls.set(n, el);
      }
    }
  }

  function bindMousePianoKey(el, note) {
    let pressed = false;
    const down = (e) => {
      e.preventDefault();
      pressed = true;
      handleIncomingMidi([0x90, note, 108], "ui");
    };
    const up = () => {
      if (!pressed) return;
      pressed = false;
      handleIncomingMidi([0x80, note, 0], "ui");
    };
    el.addEventListener("mousedown", down);
    el.addEventListener("mouseup", up);
    el.addEventListener("mouseleave", up);
  }

  function updateTopPills(serverStatus) {
    if (!serverStatus) syncFpgaRigFlags();
    if (serverStatus) {
      const mpkPill = document.getElementById("pillMpk");
      mpkPill.querySelector(".dot").classList.toggle("on", Boolean(serverStatus.mpk_connected));
      document.getElementById("mpkLabel").textContent = serverStatus.mpk_connected
        ? "MPK mini 3: LIVE"
        : "MPK mini: unplugged";

      ui.hwMirror = Boolean(serverStatus.hardware_mirror);
      if (serverStatus.https_port) {
        ui.httpsPort = Number(serverStatus.https_port);
      }

      if (serverStatus.fpga_pcm) {
        const fp = serverStatus.fpga_pcm;
        ui.fpgaFps = fp.fps || 0;
        ui.fpgaDrops = fp.seq_drops || 0;
        ui.fpgaVoices = fp.active_voices || 0;
        if (fp.streaming && !ui.fpgaStreaming) {
          ui.fpgaStreaming = true;
          ui.fpgaLastPacketAt = performance.now();
          syncAudioParams();
        }
      }
    }

    const fpgaPill = document.getElementById("pillFpgaPcm");
    const fpgaDot = document.getElementById("dotFpgaPcm");
    fpgaPill.classList.toggle("streaming", ui.fpgaStreaming);
    fpgaDot.classList.toggle("on", ui.fpgaStreaming);
    document.getElementById("fpgaPcmLabel").textContent = ui.fpgaStreaming
      ? `Spartan-6 PCM: LIVE ${ui.fpgaSrKhz}k · ${ui.fpgaVoices}v · ${ui.fpgaDrops} drop`
      : "Spartan-6 PCM: standby";

    document.getElementById("dotPapilio").classList.toggle("on", ui.hwMirror);
    document.getElementById("papilioLabel").textContent = ui.hwMirror
      ? "MPK->FPGA Direct: ON"
      : "MPK->FPGA: Split/DAW";

    document.getElementById("dotExtIn").classList.toggle("warn", ui.extAudioOn);
    document.getElementById("extInLabel").textContent = ui.extAudioOn ? "PC Line-In: LIVE" : "PC Line-In: OFF";
  }

  function setHardwareMirror(enabled) {
    ui.hwMirror = enabled;
    sendWs({ type: "set_mirror", enabled });
    updateTopPills();
  }

  function sendWs(obj) {
    if (ws && ws.readyState === WebSocket.OPEN) {
      ws.send(JSON.stringify(obj));
    }
  }

  function connectWebSocket() {
    const proto = location.protocol === "https:" ? "wss:" : "ws:";
    ws = new WebSocket(`${proto}//${location.host}/ws`);
    ws.binaryType = "arraybuffer";

    ws.onopen = () => {
      document.getElementById("wsLatencyLabel").textContent = `Connected to Pi 4 (${location.host})`;
      sendWs({ type: "ping", t: performance.now() });
      syncAllFpgaParams();
    };

    ws.onmessage = (ev) => {
      if (ev.data instanceof ArrayBuffer) {
        ingestFpgaBinaryPacket(ev.data);
        return;
      }
      let msg;
      try {
        msg = JSON.parse(ev.data);
      } catch (_) {
        return;
      }
      if (msg.type === "midi") {
        handleIncomingMidi(msg.bytes, msg.src);
      } else if (msg.type === "status") {
        updateTopPills(msg.status);
      } else if (msg.type === "pong") {
        const rtt = Math.max(0.2, performance.now() - Number(msg.t || 0)).toFixed(1);
        const modeTag = ui.fpgaStreaming ? `Spartan-6 ${ui.fpgaSrKhz}kHz Lossless PCM` : "WebAudio Mode";
        document.getElementById("wsLatencyLabel").textContent = `${modeTag} · ${rtt} ms LAN RTT`;
      }
    };

    ws.onclose = () => {
      document.getElementById("wsLatencyLabel").textContent = "Reconnecting to Pi 4...";
      setTimeout(connectWebSocket, 1200);
    };
  }

  function initDirectBrowserWebMidi() {
    if (!navigator.requestMIDIAccess) return;
    navigator
      .requestMIDIAccess()
      .then((access) => {
        for (const input of access.inputs.values()) {
          input.onmidimessage = (e) => handleIncomingMidi(Array.from(e.data), "webmidi");
        }
      })
      .catch(() => {});
  }

  // ---------------------------------------------------------------------------
  // 11. Wire DOM Event Listeners
  // ---------------------------------------------------------------------------
  function wireEvents() {
    document.getElementById("btnStartAudio").onclick = () => initAudioEngine();
    document.body.addEventListener(
      "pointerdown",
      () => {
        if (ctx && ctx.state === "suspended") ctx.resume();
      },
      { passive: true }
    );

    document.getElementById("selAudioEngine").onchange = (e) => {
      ui.engineSelect = e.target.value;
      initAudioEngine();
      syncAudioParams();
      sendWs({ type: "set_pcm_stream", enabled: ui.engineSelect !== "webaudio" });
      logMidi(`Audio Source -> ${effectiveEngine().toUpperCase()}`);
    };

    document.getElementById("btnHwMirror").onclick = () => setHardwareMirror(!ui.hwMirror);
    document.getElementById("btnExtAudio").onclick = () => toggleExternalAudioInput();
    let lcdHiZ = false;
    document.getElementById("btnLcdContrast").onclick = () => {
      lcdHiZ = !lcdHiZ;
      sendFpgaMidi([0xb0, 85, lcdHiZ ? 127 : 0]);
      document.getElementById("lcdContrastLabel").textContent = lcdHiZ ? "LCD Ref: Hi-Z" : "LCD Ref: GND";
      logMidi(`MegaWing LCD Contrast Pin (WC14) -> ${lcdHiZ ? "Hi-Z INPUT (v1.3.1 LCDs)" : "GND LOW (v1.0-1.2 LCDs)"}`);
    };
    document.getElementById("selAudioInput").onchange = async (e) => {
      selectedAudioDeviceId = e.target.value;
      if (ui.extAudioOn) {
        try {
          await connectExternalAudioDevice(selectedAudioDeviceId);
        } catch (err) {
          logMidi("Device switch error: " + err.message);
        }
      }
    };

    // If redirected to HTTPS via ?linein=1, update unlock button hint so 1 click powers on Audio + Guitar Line-In
    if (location.protocol === "https:" && new URLSearchParams(location.search).get("linein") === "1") {
      const startBtn = document.getElementById("btnStartAudio");
      startBtn.textContent = "POWER ON FPGA PCM + GUITAR LINE-IN (HTTPS 48 kHz)";
      startBtn.onclick = async () => {
        await initAudioEngine();
        await toggleExternalAudioInput();
      };
    }

    document.getElementById("btnModeCapture").onclick = () => setKeyMode("capture");
    document.getElementById("btnModeSplit").onclick = () => setKeyMode("split");

    document.getElementById("inpBpm").oninput = (e) => {
      ui.bpm = Math.max(50, Math.min(220, Number(e.target.value) || 116));
    };
    document.getElementById("selBars").onchange = (e) => {
      ui.bars = Number(e.target.value) || 2;
      renderTracks();
    };
    document.getElementById("btnMetro").onclick = () => {
      initAudioEngine();
      ui.metroOn = !ui.metroOn;
      updateTransportUI();
    };
    document.getElementById("btnPlay").onclick = () => {
      initAudioEngine();
      ui.playing = !ui.playing;
      if (ui.playing) {
        ui.loopStartTime = ctx ? ctx.currentTime : 0;
        ui.lastLoopBeat = -1;
      } else {
        ui.recording = false;
      }
      updateTransportUI();
    };
    document.getElementById("btnRec").onclick = () => toggleLooperRecord();

    document.getElementById("btnWavRec").onclick = async () => {
      await initAudioEngine();
      if (!ui.wavRecording) {
        ui.wavBuffersL = [];
        ui.wavBuffersR = [];
        ui.wavRecording = true;
        document.getElementById("btnWavRec").classList.add("active");
        document.getElementById("btnWavRec").textContent = "STOP & SAVE WAV";
      } else {
        stopAndSaveWav();
      }
    };

    document.getElementById("btnPanic").onclick = () => {
      ui.heldNotes = [];
      for (const n of Array.from(activeVoices.keys())) releaseSynthVoice(n, true);
      sendFpgaMidi([0xb0, 123, 0]);
      fetch("/api/papilio/panic", { method: "POST" }).catch(() => {});
      logMidi("All Notes Off (Spartan-6 FPGA + WebAudio)");
    };

    document.getElementById("selPreset").onchange = (e) => loadPreset(Number(e.target.value));
    document.querySelectorAll("#presetPills .p-pill").forEach((b) => {
      b.onclick = () => loadPreset(Number(b.dataset.preset));
    });
    document.getElementById("chkArp").onchange = (e) => {
      ui.arpOn = e.target.checked;
      ui.heldNotes = [];
    };

    const bindRange = (id, prop, fmtFn, ccForFpga = null) => {
      const el = document.getElementById(id);
      el.addEventListener("input", () => {
        ui[prop] = Number(el.value);
        const valEl = document.getElementById("val" + id.slice(2));
        if (valEl && fmtFn) valEl.textContent = fmtFn(ui[prop]);
        syncAudioParams();
        if (ccForFpga !== null && el.dataset.skipFpga !== "1") {
          sendFpgaMidi([0xb0, ccForFpga, Math.round(ui[prop] * 127)]);
        }
      });
    };

    bindRange("slCutoff", "cutoff", (v) => {
      const hz = cutoffNormToHz(v);
      return hz >= 1000 ? `${(hz / 1000).toFixed(1)} kHz` : `${Math.round(hz)} Hz`;
    }, 70);
    bindRange("slReso", "reso", (v) => `${Math.round(v * 100)}%`, 71);
    bindRange("slTimbre", "timbre", (v) => `${Math.round(v * 100)}%`, 72);
    bindRange("slAttack", "attack", (v) => `${Math.round(3 + Math.pow(v, 2) * 1200)} ms`, 73);
    bindRange("slDecay", "decay", (v) => `${Math.round(v * 100)}%`, 74);
    bindRange("slRelease", "release", (v) => `${Math.round(30 + Math.pow(v, 2) * 1800)} ms`, 75);
    bindRange("slSynthVol", "synthVol", null);

    document.getElementById("chkChorus").onchange = (e) => {
      ui.chorusOn = e.target.checked;
      syncAudioParams();
      sendFpgaMidi([0xb0, 82, (ui.chorusOn ? 1 : 0) | (ui.delayOn ? 2 : 0)]);
    };
    document.getElementById("chkDelay").onchange = (e) => {
      ui.delayOn = e.target.checked;
      syncAudioParams();
      sendFpgaMidi([0xb0, 82, (ui.chorusOn ? 1 : 0) | (ui.delayOn ? 2 : 0)]);
    };

    // Distortion Pedal Controls -> Drive both Spartan-6 Hardware Distortion & WebAudio!
    document.getElementById("btnStomp").onclick = () => togglePedal();
    document.querySelectorAll("#circuitSelector .c-btn").forEach((b) => {
      b.onclick = () => setDistMode(b.dataset.mode, true);
    });
    bindRange("slDrive", "drive", (v) => `${Math.round(v * 100)}%`, 76);
    bindRange("slMix", "mix", (v) => `${Math.round(v * 100)}%`, 77);
    bindRange("slTone", "tone", (v) => `${(toneNormToHz(v) / 1000).toFixed(1)} kHz`, 78);
    bindRange("slPedalOut", "pedalOut", (v) => `${((v - 0.72) * 18).toFixed(1)} dB`, 83);
    document.getElementById("chkCabSim").onchange = (e) => {
      ui.cabSimOn = e.target.checked;
      syncAudioParams();
    };

    document.getElementById("btnClearAllTracks").onclick = () => {
      ui.tracks.forEach((t) => (t.events = []));
      renderTracks();
    };

    document.getElementById("selSplitBase").onchange = (e) => {
      ui.splitBaseNote = Number(e.target.value);
      renderKeyboard();
    };
    document.getElementById("btnLearnBase").onclick = (e) => {
      ui.learningBase = !ui.learningBase;
      e.target.classList.toggle("arm-on", ui.learningBase);
      if (ui.learningBase) logMidi("Press the lowest C key on your Akai MPK mini...");
    };

    document.querySelectorAll(".pad-btn").forEach((btn) => {
      btn.onclick = () => {
        initAudioEngine();
        handlePadAction(Number(btn.dataset.pad), 115, false);
      };
    });

    const qwertyMap = {
      KeyA: 0, KeyW: 1, KeyS: 2, KeyE: 3, KeyD: 4, KeyF: 5,
      KeyT: 6, KeyG: 7, KeyY: 8, KeyH: 9, KeyU: 10, KeyJ: 11, KeyK: 12,
      KeyO: 13, KeyL: 14, KeyP: 15, Semicolon: 16,
    };
    const qwertyDown = new Set();
    window.addEventListener("keydown", (e) => {
      if (e.target.tagName === "INPUT" || e.target.tagName === "SELECT") return;
      if (e.code === "Tab") {
        e.preventDefault();
        setKeyMode(ui.keyMode === "capture" ? "split" : "capture");
        return;
      }
      if (e.code === "Space") {
        e.preventDefault();
        document.getElementById("btnPlay").click();
        return;
      }
      if (e.code in qwertyMap && !qwertyDown.has(e.code)) {
        qwertyDown.add(e.code);
        handleIncomingMidi([0x90, ui.splitBaseNote + qwertyMap[e.code], 108], "qwerty");
      }
    });
    window.addEventListener("keyup", (e) => {
      if (e.code in qwertyMap) {
        qwertyDown.delete(e.code);
        handleIncomingMidi([0x80, ui.splitBaseNote + qwertyMap[e.code], 0], "qwerty");
      }
    });
  }

  wireEvents();
  renderKeyboard();
  renderTracks();
  connectWebSocket();
  initDirectBrowserWebMidi();
  requestAnimationFrame(tickSequencer);

  setInterval(() => sendWs({ type: "ping", t: performance.now() }), 5000);
})();