"""PC-only access to the original Metal Slug sound CPU and YM2610."""
import ctypes as C
import numpy as np
from prepare_roms import ROOT

RATE=55555
EVENT=np.dtype([('sample','<u4'),('reg','<u2'),('value','u1'),('pad','u1')])


class Capture:
    def __init__(self):
        self.dll=C.CDLL(str(ROOT/'build/native/Release/mslug_audio_capture.dll'))
        self.buffers=[C.create_string_buffer((ROOT/'build/roms'/p).read_bytes()) for p in ('201-m1.m1','sm1.sm1')]
        self.buffers.append(C.create_string_buffer((ROOT/'build/roms/201-v1.v1').read_bytes()+(ROOT/'build/roms/201-v2.v2').read_bytes()))
        self.dll.ms_capture_init.argtypes=[C.c_void_p]*3
        self.dll.ms_capture_render.argtypes=[C.c_void_p,C.c_uint]
        self.dll.ms_capture_events.argtypes=[C.c_void_p,C.c_uint]
        self.dll.ms_capture_marks.argtypes=[C.c_void_p,C.c_uint]
        self.dll.ms_capture_init(*self.buffers)
        self.buffer=np.empty((4096,2),dtype='i2')

    def render(self,count):
        chunks=[]
        while count:
            n=min(count,4096);got=self.dll.ms_capture_render(self.buffer.ctypes.data,n)
            if got!=n:raise ValueError(f'Capture underrun {got}/{n}')
            chunks.append(self.buffer[:n].copy());count-=n
        return np.concatenate(chunks)

    def reset(self):
        self.dll.ms_capture_reset(0);self.render(RATE//2)

    def command(self,command):self.dll.ms_capture_command(command)
    def events(self):
        events=np.empty(1000000,dtype=EVENT);count=self.dll.ms_capture_events(events.ctypes.data,len(events))
        if count==len(events):raise ValueError('Capture event limit')
        return events[:count].copy()
    def marks(self):
        marks=np.empty((1000000,4),dtype='<u4');count=self.dll.ms_capture_marks(marks.ctypes.data,len(marks))
        if count==len(marks):raise ValueError('Capture mark limit')
        return marks[:count].copy()
