#!/usr/bin/env python3
# PlayLoop FM BT: writes firmware/bsp/chip/uac_fir.h (usb.c 44.1 -> 48 kHz). Run from tools/: python3 gen_uac_fir.py, then move the header
import numpy as np, sys
L,M,N,Q=160,147,32,30
NL=N*L
fs_up=44100.0*L
fc=20500.0                       # passband edge-ish (cutoff), Hz
n=np.arange(NL)-(NL-1)/2.0
h=2*fc/fs_up*np.sinc(2*fc/fs_up*n)*np.kaiser(NL,8.0)
h*=L/h.sum()
# c[p][j] = h[p + (N-1-j)*L]
c=np.array([[h[p+(N-1-j)*L] for j in range(N)] for p in range(L)])
ci=np.round(c*(1<<Q)).astype(np.int64)
assert np.abs(ci).max()<2**31
# exact simulation of uac_tap48
def run(x):
    hist=[0]*N; out=[]; ph=0
    for v in x:
        hist=hist[1:]+[v]
        while ph<L:
            out.append(sum(ci[ph][j]*hist[j] for j in range(N))>>Q) if False else out.append(int(np.dot(ci[ph],hist))>>Q)
            ph+=M
        ph-=L
    return np.array(out,float)
with open('uac_fir.h','w') as f:
    f.write("/* SPDX-License-Identifier: GPL-3.0-only\n * 44.1 -> 48 kHz for usb.c's uac_tap48 (PlayLoop FM BT, tools/gen_uac_fir.py): a Kaiser (beta 8) windowed sinc,\n * %d taps, cut at %.0f Hz, as %d phases of %d taps (half: the prototype is symmetric), Q%d; phase p, tap j\n * (j = 0 the oldest frame of the window) = h[p + (N - 1 - j) * L] */\n" % (NL,fc,L,N,Q))
    f.write("#define UAC_FIR_L %du\n#define UAC_FIR_M %du\n#define UAC_FIR_N %du\n#define UAC_FIR_Q %d\n" % (L,M,N,Q))
    f.write("static const int32_t UAC_FIR[UAC_FIR_L / 2u][UAC_FIR_N] = {\n")
    for p in range(L//2):
        f.write("    {" + ", ".join(str(v) for v in ci[p]) + "},\n")
    f.write("};\n")
