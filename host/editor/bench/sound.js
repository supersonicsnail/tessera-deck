/* Small wooden knocks. */
import { bench } from './state.js';

let audio = null,
  allowed = false; // browsers want a click or a key press before the first sound

export function allowSound() {
  allowed = true;
}

export function thud(pitch, volume = 0.2, seconds = 0.07) {
  if (!bench.sound || !allowed) return;
  try {
    audio ??= new AudioContext();
    const now = audio.currentTime,
      tone = audio.createOscillator(),
      loudness = audio.createGain();
    tone.type = 'triangle';
    tone.frequency.setValueAtTime(pitch * 1.6, now);
    tone.frequency.exponentialRampToValueAtTime(pitch * 0.7, now + seconds);
    loudness.gain.setValueAtTime(volume, now);
    loudness.gain.exponentialRampToValueAtTime(0.0008, now + seconds * 1.7);
    tone.connect(loudness).connect(audio.destination);
    tone.start(now);
    tone.stop(now + seconds * 2);
  } catch {} // a PC without sound still works
}
export const knock = (volume) => thud(210 + Math.random() * 50, Math.min(0.22, volume));
export const click = () => thud(900, 0.08, 0.025);
