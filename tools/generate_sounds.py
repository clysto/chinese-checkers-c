"""Rebuild the original pocket checkers cues with Python 3 and ffmpeg."""
from array import array
from math import exp, pi, sin
from pathlib import Path
from random import Random
from subprocess import run
from sys import byteorder

RATE = 44100
OUT = Path(__file__).resolve().parents[1] / "wechat" / "sounds"


def render(name, hits, peak, chime=False):
    # The brief impact and independently damped modes give the stones a hard
    # edge and a softer wood resonance. The ending cues use tuned mallets.
    modes = ((1, 1, .108), (2, .16, .062), (3.99, .18, .032), (5.32, .045, .023)) if chime else (
        (1, 1, .023), (1.58, .60, .016), (2.71, .44, .012), (4.15, .30, .008), (6.83, .19, .004))
    tail = .53 if chime else .135
    samples = [0.] * int((hits[-1][0] + tail) * RATE)
    noise = Random(name)
    for start, hz, gain in hits:
        offset = round(start * RATE)
        for i in range(len(samples) - offset):
            t = i / RATE
            tone = sum(a * sin(2 * pi * hz * ratio * t) * exp(-t / decay)
                       for ratio, a, decay in modes)
            impact = (0.04 if chime else 0.56) * noise.uniform(-1, 1) * exp(-t / .0024)
            attack = 1 - exp(-t / (.0025 if chime else .00025))
            samples[offset + i] += gain * (tone + impact) * attack
    encode(name, samples, peak)


def retry():
    # Two rounded, descending beeps in one clip so the gap is stable on phones.
    samples = [0.] * round(.38 * RATE)
    for start, hz, duration in [(0, 493.88, .135), (.18, 369.99, .19)]:
        offset = round(start * RATE)
        for i in range(round(duration * RATE)):
            t = i / RATE
            phase = 2 * pi * hz * (t - .06 * t * t / duration)
            envelope = sin(.5 * pi * min(1, t / .012, (duration - t) / .055)) ** 2
            samples[offset + i] = envelope * (sin(phase) + .16 * sin(2 * phase) + .07 * sin(3 * phase))
    encode('retry', samples, .29)


def encode(name, samples, peak):
    scale = 32767 * peak / max(map(abs, samples))
    pcm = array('h', (round(v * scale * min(1, (len(samples) - i) / 600))
                      for i, v in enumerate(samples)))
    if byteorder != 'little':
        pcm.byteswap()
    run(['ffmpeg', '-loglevel', 'error', '-y', '-f', 's16le', '-ar', str(RATE),
         '-ac', '1', '-i', 'pipe:0', '-c:a', 'libmp3lame', '-b:a', '96k',
         '-map_metadata', '-1', str(OUT / (name + '.mp3'))], input=pcm.tobytes(), check=True)


if __name__ == '__main__':
    OUT.mkdir(exist_ok=True)
    render('select', [(0, 1050, 1)], .29)
    render('move', [(0, 585, 1), (.014, 510, .26)], .54)
    # Keep immediate book replies audible as a separate tap.
    render('reply', [(.072, 428, 1), (.09, 395, .32)], .52)
    render('undo', [(0, 810, .78), (.082, 555, 1)], .39)
    render('win', [(0, 523.25, .78), (.105, 659.25, .8), (.212, 784, .83),
                   (.35, 1046.5, 1), (.35, 523.25, .37)], .44, True)
    render('loss', [(0, 587.33, .87), (.155, 493.88, .7), (.32, 392, .9)], .36, True)
    render('draw', [(0, 523.25, .8), (.17, 587.33, .65), (.17, 392, .53)], .35, True)
    retry()
