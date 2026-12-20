"""Render 晴庭, an original 32-bar loop for Pocket Checkers. Requires NumPy and FFmpeg."""
from pathlib import Path
from subprocess import run

import numpy as np

RATE = 44100
BEAT = 60 / 90
OUT = Path(__file__).resolve().parents[1] / 'wechat' / 'sounds' / 'garden.mp3'

# D major, 3/4. The first pitch is the bass, followed by four plucked strings.
CHORDS = {
    'D':  (38, 57, 62, 64, 66), 'A/C#': (37, 57, 61, 64, 71),
    'Bm': (35, 54, 59, 62, 69), 'F#m':  (42, 57, 61, 64, 69),
    'G':  (43, 55, 59, 62, 69), 'D/F#': (42, 57, 62, 66, 69),
    'Em': (40, 55, 59, 62, 67), 'A':    (45, 57, 61, 64, 71),
}
# One entry per eighth note. Zero leaves room for the previous note to ring.
SCORE = [
    ('D',    [0, 0, 66, 69, 76, 0]), ('A/C#', [73, 0, 0, 71, 69, 0]),
    ('Bm',   [66, 0, 69, 71, 74, 0]), ('F#m', [69, 0, 0, 0, 0, 0]),
    ('G',    [0, 67, 71, 74, 78, 0]), ('D/F#', [76, 0, 74, 0, 69, 66]),
    ('Em',   [67, 0, 71, 0, 69, 0]), ('A', [64, 0, 0, 0, 0, 0]),

    ('D',    [0, 0, 66, 69, 76, 0]), ('A/C#', [73, 0, 0, 71, 69, 64]),
    ('Bm',   [66, 0, 69, 71, 74, 0]), ('F#m', [76, 0, 73, 0, 0, 0]),
    ('G',    [71, 0, 0, 74, 78, 0]), ('D/F#', [81, 0, 78, 76, 74, 0]),
    ('Em',   [71, 0, 67, 0, 64, 0]), ('A', [69, 0, 0, 0, 0, 0]),

    ('G',    [0, 0, 74, 76, 78, 0]), ('A', [76, 0, 0, 73, 69, 0]),
    ('F#m',  [0, 0, 73, 74, 76, 0]), ('Bm', [74, 0, 0, 71, 66, 0]),
    ('Em',   [67, 0, 0, 69, 71, 0]), ('D/F#', [69, 0, 66, 0, 62, 0]),
    ('G',    [0, 67, 69, 71, 74, 0]), ('A', [73, 0, 76, 0, 0, 0]),

    ('D',    [78, 0, 76, 0, 74, 0]), ('A/C#', [73, 0, 0, 71, 69, 0]),
    ('Bm',   [66, 0, 69, 71, 74, 0]), ('F#m', [69, 0, 0, 0, 0, 0]),
    ('G',    [67, 0, 71, 0, 74, 0]), ('A', [76, 0, 73, 0, 69, 0]),
    ('D',    [74, 0, 0, 0, 0, 0]), ('D', [0, 0, 0, 0, 0, 0]),
]


def compose():
    rng = np.random.default_rng(210)
    mix = np.zeros(round(RATE * len(SCORE) * 3 * BEAT))

    def add(beat, wave, level):
        start = round(RATE * (beat * BEAT + rng.normal(0, .006))) % len(mix)
        cut = min(len(wave), len(mix) - start)
        mix[start:start + cut] += level * wave[:cut]
        mix[:len(wave) - cut] += level * wave[cut:]

    def note(beat, midi, voice, level, length):
        t = np.arange(round(RATE * length)) / RATE
        freq = 440 * 2 ** ((midi - 69 + rng.normal(0, .017)) / 12)
        phase = 2 * np.pi * freq * t
        if voice == 'guitar':
            # A nylon pluck sharpens briefly at the attack. The pick position
            # and faster decay of the higher partials change with each note.
            pick = rng.uniform(.17, .29)
            phase += .21 * (1 - np.exp(-40*t))
            wave = sum(np.sin(k * np.pi * pick) / k**1.3 *
                       np.sin(k * phase * (1 + .000028 * k*k)) *
                       np.exp(-(1.5 + .48*k + .081*k*k)*t) for k in range(1, 10))
            wave += .028 * rng.normal(size=t.size) * np.exp(-180*t)
            attack = .002
        elif voice == 'bass':
            wave = (np.sin(phase) + .34 * np.sin(2*phase) + .12 * np.sin(3*phase)) * np.exp(-2.4*t)
            attack = .014
        elif voice == 'bell':
            wave = (np.sin(phase) + .25*np.sin(2.998*phase)*np.exp(-5*t)
                    + .12*np.sin(5.03*phase)*np.exp(-9*t)) * np.exp(-2.3*t)
            attack = .004
        else:  # Two soft, slightly detuned tines and a short mallet transient.
            hammer = .52 * np.sin(2*phase) * np.exp(-8*t)
            wave = (.62*np.sin(phase + hammer) + .38*np.sin(phase * 1.0017 + hammer)
                    + .16*np.sin(2*phase)*np.exp(-4*t)) * np.exp(-1.75*t)
            attack = .009
        wave *= (1 - np.exp(-t/attack)) * np.minimum(1, (length - t)/.13)
        add(beat, wave, level * rng.uniform(.91, 1.07))

    for bar, (symbol, melody) in enumerate(SCORE):
        beat = 3 * bar
        chord = CHORDS[symbol]
        note(beat, chord[0], 'bass', .47, 1.8)
        pattern = (1, 3, 4, 2, 3, 2) if bar % 2 == 0 else (1, 2, 4, 3, 2, 3)
        for i, string in enumerate(pattern):
            if i == 5 and bar % 4 == 3 or bar == 31 and i > 2:
                continue
            note(beat + i/2, chord[string], 'guitar', (.45, .30, .36, .26, .34, .24)[i], 1.15)
        for i, pitch in enumerate(melody):
            if pitch:
                note(beat + i/2, pitch, 'keys', .33 if i % 2 else .41, 1.5)
        if bar in (3, 7, 15, 23, 27, 31):
            note(beat+1.5, chord[3]+12, 'bell', .125, 1.7)
            note(beat+2, chord[2]+12, 'bell', .105, 1.7)
        if 8 <= bar < 24:
            note(beat+2, chord[1]-12, 'bass', .18, .56)
            for i in (1, 3, 5):
                t = np.arange(round(.09*RATE))/RATE
                brush = np.diff(rng.normal(size=t.size+1)) * (t*80) * np.exp(-88*t)
                add(beat + i/2, brush, .022)

    # Circular convolution wraps the room tail across the loop boundary.
    t = np.arange(RATE * 2) / RATE
    room = rng.normal(size=t.size) * np.exp(-4.2*t) * np.minimum(1, 28*t)
    room /= np.linalg.norm(room)
    wet = np.fft.irfft(np.fft.rfft(room, mix.size) * np.fft.rfft(mix))
    mix += .16 * wet + .065 * np.roll(mix, round(RATE * BEAT * .75))
    return (.78 * mix / max(abs(mix))).astype('<f4')


if __name__ == '__main__':
    OUT.parent.mkdir(exist_ok=True)
    run(['ffmpeg', '-v', 'error', '-y', '-f', 'f32le', '-ar', str(RATE), '-ac', '1',
         '-i', 'pipe:0', '-c:a', 'libmp3lame', '-b:a', '80k', str(OUT)],
        input=compose().tobytes(), check=True)
