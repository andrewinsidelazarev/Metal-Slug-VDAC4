"""Execute the packaged Xtensa application/modules in ESP32-S3 QEMU, never a device."""
import hashlib
import argparse
import importlib.util
import json
import os
from pathlib import Path
import re
import subprocess
import struct
import sys
import time
from prepare_roms import ROOT


def render_first_frame(build):
    from PIL import Image
    raw=(build/'frames.ft').read_bytes();ram=bytearray(3*1024*1024);dl=bytearray(8192);used=0;at=0
    commands=bytearray(4096);read=0
    while at<len(raw):
        address,words=struct.unpack_from('<II',raw,at);at+=8;data=raw[at:at+words*4];at+=words*4
        if len(data)!=words*4:raise ValueError('Incomplete FT trace')
        if address<0x300000:ram[address:address+len(data)]=data
        # The fixture records actual writes performed by CMD_APPEND/MEMCPY as
        # well as the resulting DL. Do not execute their FIFO input twice.
        elif 0x308000<=address<0x309000 or address==0x3020fc:pass
        elif address<0x302000:
            if address==0x300000:used=0
            pos=address-0x300000;dl[pos:pos+len(data)]=data;used=max(used,pos+len(data))
        elif address==0x302054 and used!=1989*4:
            model_path=Path('E:/zx')/'Tang Nano 20k VDAC/VDAC4/Tang Nano 20k/Firmware/scripts/ft_render_model.py'
            spec=importlib.util.spec_from_file_location('xtensa_ft_model',model_path)
            model=importlib.util.module_from_spec(spec);sys.modules[spec.name]=model;spec.loader.exec_module(model)
            image=Image.frombytes('RGB',(1024,768),model.Renderer(ram).render(struct.unpack(f'<{used//4}I',dl[:used])))
            image.save(build/'first-frame.png')
            bright=sum(count for count,color in image.getcolors(1024*768) if max(color)>=64)
            if bright<2304:raise ValueError('First actual Xtensa frame is blank or lacks visible game graphics')
            return
    raise ValueError('No game display list in actual Xtensa trace')


def main():
    parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('--fragmentation-regression',action='store_true')
    parser.add_argument('--catalog-regression',action='store_true')
    parser.add_argument('--spi-regression',action='store_true',help='Reproduce the installed AEBA3D75 Evo SPI gate bug')
    parser.add_argument('--spi-blocked',action='store_true',help='Inject ignored Evo SPI and require startup readback to reject it')
    parser.add_argument('--stack-regression',action='store_true',help='Run DFBF1483 with a real internal heap whose largest hole is <=23552 bytes')
    parser.add_argument('--ramg-regression',action='store_true',help='Run 772AB861 with asynchronous Evo DMA and detect concurrent BL616 RAM_G memory commands')
    parser.add_argument('--logic-frames',type=int,default=12000)
    parser.add_argument('--dat',type=Path,default=ROOT/'build/assets/MSLUG.DAT',help='Development DAT, without replacing build/assets or dist')
    parser.add_argument('--runtime-reserve',type=int,default=1280*1024)
    parser.add_argument('--io-delay-per-kib-ms',type=int,default=2,help='Controlled transport delay for functional stress; no hardware timing claim')
    parser.add_argument('--async-e4',action='store_true',help='Let BL616 run during the simulated SD latency of a file read')
    parser.add_argument('--line-swap-ms',type=int,default=17,
                        help='Fixed SLOT1 LINE hold in QEMU; leave 17 for historical stress comparisons')
    parser.add_argument('--logic-clock-input',action='store_true',
                        help='Schedule test input against game logic frames for closer A/B replay')
    parser.add_argument('--attract-only',action='store_true',
                        help='Leave controls neutral and exercise the unattended attract sequence')
    args=parser.parse_args()
    if args.attract_only and args.logic_clock_input:parser.error('Choose a single input mode')
    if not 1<=args.line_swap_ms<=255:parser.error('LINE hold must be 1..255 ms')
    if sum((args.fragmentation_regression,args.catalog_regression,args.spi_regression,args.spi_blocked,args.stack_regression,args.ramg_regression))>1:parser.error('Choose one regression')
    if not 3000<=args.logic_frames<=24000:parser.error('Logic frame count must be 3000..24000')
    build=ROOT/'build/qemu'
    (build/'package-path.txt').write_text(str(args.dat.resolve()).replace('\\','/'),encoding='utf-8')
    test_flags=int(args.catalog_regression)|(int(args.spi_blocked)<<1)|(int(args.spi_regression)<<2)|(int(args.stack_regression)<<3)|(int(args.ramg_regression)<<4)|(int(args.async_e4)<<5)|(int(args.logic_clock_input)<<6)|(int(args.attract_only)<<7)|(args.line_swap_ms<<8)
    (build/'boot-test.cfg').write_bytes(struct.pack('<6I',1536*1024,int(args.fragmentation_regression),args.runtime_reserve,test_flags,args.logic_frames,args.io_delay_per_kib_ms))
    image=bytearray(b'\xff'*(8*1024*1024))
    for offset,name in json.loads((build/'flasher_args.json').read_text())['flash_files'].items():
        data=(build/name).read_bytes();at=int(offset,0);image[at:at+len(data)]=data
    disk=build/'storage.bin';disk.write_bytes(image)
    exe=Path(r'E:/zx/esp/.espressif/tools/qemu-xtensa/esp_develop_9.2.2_20250817/qemu/bin/qemu-system-xtensa.exe')
    env=os.environ.copy();env['PATH']=r'C:/Users/andre/AppData/Local/Programs/Git/mingw64/bin;'+env['PATH']
    prefix='stack-regression-' if args.stack_regression else 'spi-regression-' if args.spi_regression else 'spi-blocked-' if args.spi_blocked else 'catalog-regression-' if args.catalog_regression else 'regression-' if args.fragmentation_regression else ''
    if args.ramg_regression:prefix='ramg-regression-'
    if args.async_e4:prefix='async-e4-'+prefix
    log=build/(prefix+'run.log')
    source=ROOT/('build/regression/code3-555f290e' if args.fragmentation_regression else 'build/esp')
    files=[source/'mslug.app.elf']+[source/f'MSCODE{i}.ELF' for i in range(4)]
    if args.catalog_regression:files[0]=ROOT/'build/catalog-fix-20261116/baseline/build/esp/mslug.app.elf'
    if args.spi_regression:files[0]=ROOT/'build/gpu-dma-fix-20261116/baseline/build/esp/mslug.app.elf'
    if args.stack_regression:files[0]=ROOT/'build/logic-stack-fix-20261116/baseline/build/esp/mslug.app.elf'
    if args.ramg_regression:files[0]=ROOT/'build/spi-overflow-20261117/baseline/mslug.app.elf'
    hashes={p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in files}
    with log.open('wb') as out:
        proc=subprocess.Popen([str(exe),'-machine','esp32s3','-nographic','-m','8M',
            '-drive',f'file={disk},if=mtd,format=raw','-no-reboot','-semihosting-config','enable=on,target=native',
            *os.environ.get('QEMU_EXTRA','').split()],
            cwd=ROOT,env=env,stdout=out,stderr=subprocess.STDOUT)
        try:
            began=time.monotonic()
            while proc.poll() is None and time.monotonic()-began<600:
                time.sleep(.5)
                text=log.read_bytes()
                if any(s in text for s in (b'TEST PASS',b'TEST RAM_G REGRESSION REPRODUCED',b'TEST STACK REGRESSION REPRODUCED',b'TEST REGRESSION REPRODUCED',b'TEST CATALOG REGRESSION REPRODUCED',b'TEST SPI REGRESSION REPRODUCED',b'TEST SPI BLOCK DETECTED',b'TEST FAIL',b'abort()',b'Guru Meditation',b'Stack canary watchpoint')):break
        finally:
            if proc.poll() is None:proc.terminate()
            proc.wait()
    output=log.read_text(encoding='utf-8',errors='replace');print(output[-6000:])
    regression=args.fragmentation_regression or args.catalog_regression or args.spi_regression or args.spi_blocked or args.stack_regression
    regression=regression or args.ramg_regression
    passed=('TEST STACK REGRESSION REPRODUCED' in output) if args.stack_regression else ('TEST SPI REGRESSION REPRODUCED' in output) if args.spi_regression else ('TEST SPI BLOCK DETECTED' in output) if args.spi_blocked else ('TEST CATALOG REGRESSION REPRODUCED' in output) if args.catalog_regression else ('TEST REGRESSION REPRODUCED' in output) if args.fragmentation_regression else ('TEST PASS' in output)
    if args.ramg_regression:passed='TEST RAM_G REGRESSION REPRODUCED' in output
    order=list(map(int,re.findall(r'TEST relocate MSCODE(\d)\.ELF result=0',output)))
    if not regression:
        expected=list(map(int,re.search(r'^#define MS_MODULE_BOOT_ORDER ([0-9,]+)$',(ROOT/'include/module_order.h').read_text(),re.M)[1].split(',')))
        passed=passed and order==expected
    if passed and not regression:render_first_frame(build)
    if not regression:passed=passed and 'MS GPU DMA verified 512 bytes' in output and bool(re.search(r'TEST Evo SPI transfers=\d+ blocked=0',output))
    fragmented=re.search(r'TEST fragmented internal heap free=(\d+) largest=(\d+)',output)
    fragmented_memory={'free':int(fragmented[1]),'largest':int(fragmented[2])} if fragmented else None
    task_stacks=[dict(zip(('id','bytes','used','free'),map(int,row))) for row in re.findall(r'TEST task stack id=(\d+) bytes=(\d+) used=(\d+) free=(\d+)',output)]
    logic=re.search(r'TEST logic frames=(\d+)',output)
    frames=int(logic[1]) if logic else 0
    if not regression:passed=passed and bool(fragmented_memory and fragmented_memory['largest']<=23552) and frames>=args.logic_frames
    if args.stack_regression:passed=passed and fragmented_memory is not None and 'TEST task creation failed bytes=24576' in output
    heaps=[{'free':int(f),'largest':int(l)} for f,l in re.findall(r'TEST fragmented internal heap free=(\d+) largest=(\d+) limit=23552',output)]
    stacks=[dict(zip(('id','bytes','used','free'),map(int,m))) for m in re.findall(r'TEST task stack id=(\d+) bytes=(\d+) used=(\d+) free=(\d+)',output)]
    frame_count=re.search(r'TEST logic frames=(\d+)',output)
    pcm_match=re.search(r'TEST PCM DMA=(\d+) prefill=(\d+) simulatedUnderrunFrames=(\d+) ioDelayPerKiB=(\d+)',output)
    pcm=dict(zip(('dma_frames','prefill_frames','simulated_underrun_frames','io_delay_per_kib_ms'),map(int,pcm_match.groups()))) if pcm_match else None
    if episodes:=re.search(r'TEST PCM underrunEpisodes=(\d+)',output):
        if pcm is not None:pcm['simulated_underrun_episodes']=int(episodes[1])
    full=re.search(r'TEST GAMEPLAY frames=(\d+) elapsedMs=(\d+) maxGapMs=(\d+) bootMs=(\d+)',output)
    gameplay=dict(zip(('frames','elapsed_ms','max_gap_ms','boot_ms'),map(int,full.groups()))) if full else None
    if not regression:passed=passed and bool(heaps) and all(16384<=h['largest']<=23552 for h in heaps) and bool(frame_count) and int(frame_count[1])>=args.logic_frames
    if not regression:passed=passed and bool(pcm and pcm['dma_frames']==3840 and pcm['prefill_frames']>=2048)
    if not regression:passed=passed and bool(gameplay and gameplay['frames']>=20 and gameplay['elapsed_ms'])
    match=re.search(r'TEST SLOT1 LINE swap delay ms=(\d+)',output)
    line_swap_ms=int(match[1]) if match else 17
    input_by_frame='TEST input by logic frame=1' in output
    attract_only='TEST attract-only=1' in output
    passed=passed and line_swap_ms==args.line_swap_ms and input_by_frame==args.logic_clock_input and attract_only==args.attract_only
    report={'passed':passed,'line_swap_ms':line_swap_ms,'input_by_frame':input_by_frame,'attract_only':attract_only,'scope':'actual Xtensa ELFs, real firmware relocation, ESP32-S3 QEMU; simulated SD/FT/PCM',
            'io_delay_per_kib_ms':args.io_delay_per_kib_ms,'independent_e4_wait':args.async_e4,
            'pcm_stress':pcm,
            'gameplay':gameplay,
            'elf_sha256':hashes,
            'dat_sha256':hashlib.sha256(args.dat.read_bytes()).hexdigest(),
            'BL616_actual_source':True,
            'asynchronous_Evo_DMA_vs_BL616':True,
            'RAM_G_overlap_detection':'conservative guard invariant; byte drops reproduced separately in unchanged RTL',
            'Evo_HOT_pin_timing_modeled':False,
            'first_frame_rendered':passed and not regression,
            'firmware_reserve_bytes':1536*1024,
            'runtime_reserve_bytes':args.runtime_reserve,
            'fragmented_internal_memory':fragmented_memory,'logic_frames':frames,'task_stacks':task_stacks,
            'allocation_header_bytes':16,
            'Evo_SPI_gate_modeled':True,'Evo_DMA_readback_verified':not regression and 'MS GPU DMA verified 512 bytes' in output,
            'fixture_sha256':hashlib.sha256((ROOT/'tests/qemu/main/main.c').read_bytes()).hexdigest(),
            'fragmented_internal_heap':heaps,'task_stacks':stacks,'logic_frames':int(frame_count[1]) if frame_count else 0,
            'code_module_order':order,
            'task_stack_free_bytes':list(map(int,re.findall(r'TEST task exit stack_free=(\d+)',output)))}
    (build/(prefix+'report.json')).write_text(json.dumps(report,indent=2)+'\n')
    if not report['passed']:raise SystemExit(1)


if __name__=='__main__':main()
