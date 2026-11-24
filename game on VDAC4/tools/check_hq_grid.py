"""Prove that tiled 1.6x FT812 drawing preserves the continuous font/image grid."""
import importlib.util
import json
import struct
import sys
import numpy as np
from PIL import Image,ImageChops
from prepare_roms import ROOT


def main():
    path=ROOT.parent/'Tang Nano 20k VDAC/VDAC4/Tang Nano 20k/Firmware/scripts/ft_render_model.py'
    spec=importlib.util.spec_from_file_location('hq_grid_model',path)
    model=importlib.util.module_from_spec(spec);sys.modules[spec.name]=model;spec.loader.exec_module(model)
    out=ROOT/'build/hq-reference';rgb=np.asarray(Image.open(out/'frame-1500-640x480.png'),dtype='uint32')
    r=(rgb[:,:,0]*31+127)//255;g=(rgb[:,:,1]*63+127)//255;b=(rgb[:,:,2]*31+127)//255
    packed=((r<<11)|(g<<5)|b).astype('<u2')
    ex5=np.asarray(model.EXPAND[5],dtype='uint8');ex6=np.asarray(model.EXPAND[6],dtype='uint8')
    reference=np.stack((ex5[r],ex6[g],ex5[b]),axis=2)
    def vertex(n):return (n*128+2)//5-8
    def edge(n):return (n*16+4)//10
    def edge_x(n):return ((n-16)*64+19)//38
    def vertex_x(n):return edge_x(n)*16
    def phase_x(n):return edge_x(n)*152+76-(n-16)*256
    reports=[]
    for name,tw,th,height in (('tiles',32,35,480),('font-line',16,18,54)):
        ram=bytearray(3*1024*1024);cursor=0
        dl=[0x02000000,0x26000007,0x04ffffff,0x100000ff,0x2000000f,0x0b000014,
            0x05000000,0x1b000000,0x1c400300,0x07000000|(7<<19)|(tw*2<<9)|th,
            0x28000000,0x29000000,0x15000098,0x16000000,0x17000000,0x18000000,0x190000a0,0x1a000000,0x1f000001]
        for y in range(0,height,th):
            h=min(th,height-y)
            for x in range(0,640,tw):
                w=min(tw,640-x);data=packed[y:y+h,x:x+w].tobytes();ram[cursor:cursor+len(data)]=data
                dw=edge_x(x+w)-edge_x(x);dh=edge(y+h)-edge(y)
                dl.extend((0x17000000|phase_x(x),0x01000000|cursor,0x08000000|(dw<<9)|dh,
                           0x40000000|((vertex_x(x)&32767)<<15)|(vertex(y)&32767)))
                cursor=(cursor+len(data)+3)&~3
        dl.extend((0x21000000,0));assert len(dl)<=2048
        actual=Image.frombytes('RGB',(1024,768),model.Renderer(ram).render(dl))
        logical=Image.new('RGB',(640,480));logical.paste(Image.fromarray(reference[:height]),(0,0))
        expected=logical.crop((16,0,624,480)).resize((1024,768),Image.Resampling.NEAREST)
        bounds=ImageChops.difference(actual,expected).getbbox();actual.save(out/f'grid-{name}.png')
        reports.append({'test':name,'passed':bounds is None,'difference_bounds':bounds,'dl_words':len(dl)})
        print(reports[-1],flush=True)
    passed=all(row['passed'] for row in reports)
    (out/'grid-report.json').write_text(json.dumps({'passed':passed,'logical_canvas':[640,480],'active_viewport':[16,0,624,480],'inverse_transform':[152,160],'tests':reports},indent=2)+'\n')
    if not passed:raise SystemExit('HQ bitmap boundaries tear the continuous source grid')


if __name__=='__main__':main()
