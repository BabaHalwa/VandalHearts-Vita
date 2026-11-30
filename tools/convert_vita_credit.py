"""Convert an authorized Vita credit MP3 to PCM using libsndfile with MP3 support."""
import math
import os
import sys
import wave
from ctypes import *

if len(sys.argv) != 3:
    sys.exit("Usage: convert_vita_credit.py INPUT.mp3 OUTPUT.wav")

class Info(Structure):
    _fields_ = [('frames', c_int64), ('rate', c_int), ('channels', c_int),
                ('format', c_int), ('sections', c_int), ('seekable', c_int)]

lib = CDLL("libsndfile.so.1")
lib.sf_open.argtypes = [c_char_p, c_int, POINTER(Info)]
lib.sf_open.restype = c_void_p
lib.sf_readf_float.argtypes = [c_void_p, POINTER(c_float), c_int64]
lib.sf_readf_float.restype = c_int64
lib.sf_close.argtypes = [c_void_p]
info = Info()
handle = lib.sf_open(os.fsencode(sys.argv[1]), 0x10, byref(info))
assert handle and info.frames > 0 and info.channels in (1, 2)
samples = (c_float * (info.frames * info.channels))()
frames = lib.sf_readf_float(handle, samples, info.frames)
lib.sf_close(handle)
assert frames > 0
values = samples[:frames * info.channels]
peak = max(map(abs, values))
rms = math.sqrt(math.fsum(x*x for x in values) / len(values))
gain = min(1, 32767 / (32768 * peak))
pcm = (c_int16 * len(values))(*(round(x * 32768 * gain) for x in values))
with wave.open(sys.argv[2], "wb") as wav:
    wav.setparams((info.channels, 2, info.rate, frames, "NONE", "not compressed"))
    wav.writeframes(bytes(pcm))
