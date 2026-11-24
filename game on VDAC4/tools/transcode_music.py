"""Transcode an existing offline music and effects bank."""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import zlib

from prepare_roms import ROOT

sys.path.insert(0, str(ROOT / 'build/video-tools'))

RATE = 44100
ALIGN = 2048
PART_ALIGN = 4096
IMA_BYTES = 1024
FLAC, PCM, IMA = 1, 2, 3
OPUS, IMA_EFFECT = 8, 9
ROW = struct.Struct('<12I')


def ffmpeg(*args, data):
    import imageio_ffmpeg
    return subprocess.run([imageio_ffmpeg.get_ffmpeg_exe(), '-v', 'error', *args],
                          input=data, capture_output=True, check=True).stdout


def wave_chunks(wave):
    if wave[:4] != b'RIFF' or wave[8:12] != b'WAVE':
        raise ValueError('Expected IMA ADPCM WAVE')
    at = 12
    while at + 8 <= len(wave):
        name, size = struct.unpack_from('<4sI', wave, at)
        start = at + 8
        if start + size > len(wave):
            raise ValueError('Incomplete WAVE chunk')
        yield name, wave[start:start + size]
        at = start + size + (size & 1)


def ima_wave(payload, channels, frames):
    """Present raw bank blocks to FFmpeg's independent IMA WAV decoder."""
    block_frames = 1 + (IMA_BYTES // channels - 4) * 2
    fmt = struct.pack('<HHIIHHHH', 17, channels, RATE, RATE * IMA_BYTES // block_frames,
                      IMA_BYTES, 4, 2, block_frames)
    header = b'WAVEfmt ' + struct.pack('<I', len(fmt)) + fmt
    header += b'fact' + struct.pack('<II', 4, frames)
    header += b'data' + struct.pack('<I', len(payload))
    return b'RIFF' + struct.pack('<I', len(header) + len(payload)) + header + payload


def encode_ima(pcm, channels, frames, wave_file):
    ffmpeg('-f', 's16le', '-ar', str(RATE), '-ac', str(channels), '-i', 'pipe:0',
           '-c:a', 'adpcm_ima_wav', '-block_size', str(IMA_BYTES), '-y', str(wave_file), data=pcm)
    chunks = dict(wave_chunks(wave_file.read_bytes()))
    codec, count, rate, _, block, bits, _, block_frames = struct.unpack_from('<HHIIHHHH', chunks[b'fmt '])
    if (codec, count, rate, block, bits, block_frames) != (17, channels, RATE, IMA_BYTES, 4, 1 + (IMA_BYTES // channels - 4) * 2):
        raise ValueError('Unexpected IMA WAVE format')
    blocks = (frames + block_frames - 1) // block_frames
    payload = chunks[b'data']
    if len(payload) != blocks * IMA_BYTES:
        raise ValueError('Unexpected IMA block count')
    decoded = ffmpeg('-i', str(wave_file), '-f', 's16le', 'pipe:1', data=None)
    original_bytes = frames * channels * 2
    if len(decoded) < original_bytes or len(decoded) > blocks * block_frames * channels * 2:
        raise ValueError('Unexpected decoded IMA duration')
    return payload, hashlib.sha256(decoded[:original_bytes]).hexdigest()


def encode_opus(pcm, channels, frames):
    stream = ffmpeg('-f', 's16le', '-ar', str(RATE), '-ac', str(channels), '-i', 'pipe:0',
                    '-map_metadata', '-1', '-fflags', '+bitexact', '-c:a', 'libopus',
                    '-b:a', '96k', '-vbr', 'off', '-ar', '48000', '-frame_duration', '20',
                    '-page_duration', '200000', '-f', 'opus', 'pipe:1', data=pcm)
    at, seq, pre_skip, end, packets = 0, 0, 0, None, 0
    while at < len(stream):
        magic, version, flags, granule, _, page, _, segments = struct.unpack_from('<4sBBQIIIB', stream, at)
        if magic != b'OggS' or version or page != seq or not 1 <= segments <= 10 or flags & ~6:
            raise ValueError('Unsupported Ogg page framing')
        laces = stream[at + 27:at + 27 + segments]
        size = sum(laces)
        data = stream[at + 27 + segments:at + 27 + segments + size]
        at += 27 + segments + size
        if len(data) != size or end is not None:
            raise ValueError('Truncated or chained stream')
        if seq == 0:
            if flags != 2 or granule or len(data) != 19 or data[:8] != b'OpusHead' or data[9] != channels or data[16:19] != bytes(3):
                raise ValueError('Unsupported Opus identification header')
            pre_skip = struct.unpack_from('<H', data, 10)[0]
        elif seq == 1:
            if flags or granule or segments != 1 or not data.startswith(b'OpusTags'):
                raise ValueError('Unsupported Opus tags')
        else:
            packets += segments
            if any(n != 240 for n in laces) or (flags not in (0, 4)):
                raise ValueError('Expected fixed 96-kbit/s 20-ms Opus packets')
            if flags == 4:
                if not (packets - 1) * 960 < granule <= packets * 960:
                    raise ValueError('Invalid Opus end granule')
                end = granule - pre_skip
            elif segments != 10 or granule != packets * 960:
                raise ValueError('Expected regular 200-ms pages for seeking')
        seq += 1
    if not end or abs(end * RATE - frames * 48000) >= 48000:
        raise ValueError('Opus duration does not match input')
    decoded = ffmpeg('-i', 'pipe:0', '-f', 's16le', 'pipe:1', data=stream)
    if len(decoded) != end * channels * 2:
        raise ValueError('Independent Opus decode has unexpected duration')
    return stream, {'decoded_frames_48000': end, 'packets': packets,
                    'pcm48_reference_sha256': hashlib.sha256(decoded).hexdigest()}


def transcode(source, manifest, music_codec='ima_adpcm', effects_codec='pcm16'):
    magic, version, header_size, rate, count, crc, bank_size = struct.unpack_from('<8s6I', source)
    if (magic, version, rate, bank_size) != (b'MSAUD001', 1, RATE, len(source)):
        raise ValueError('Invalid input bank')
    if not manifest['complete'] or hashlib.sha256(source).hexdigest() != manifest['sha256']:
        raise ValueError('Input bank does not match manifest')
    records = manifest['records']
    if count != len(records) or not 64 + ROW.size * count <= header_size <= 32768 or header_size % ALIGN:
        raise ValueError('Invalid input bank catalog size')
    output = bytearray(source[:header_size])
    struct.pack_into('<I', output, 24, 0)
    if zlib.crc32(output) != crc:
        raise ValueError('Invalid input bank CRC')

    use_opus = music_codec == 'ogg_opus'
    target_music = {'flac': FLAC, 'ima_adpcm': IMA, 'ogg_opus': OPUS}[music_codec]
    target_effect = {'pcm16': PCM, 'ima_adpcm': IMA_EFFECT}[effects_codec]
    packed_bytes_key = 'opus_bytes' if use_opus else 'ima_bytes'
    totals = {'parts': 0, 'source_bytes': 0, packed_bytes_key: 0, 'frames': 0}
    effects = {'parts': 0, 'source_bytes': 0, 'ima_bytes': 0, 'frames': 0}
    with tempfile.TemporaryDirectory() as tmp:
        wave_file = Path(tmp) / 'part.wav'
        for i, record in enumerate(records):
            at = 64 + ROW.size * i
            row = list(ROW.unpack_from(source, at))
            descriptor, flags, group, channels = row[:4]
            codec = flags & 11
            effect = codec in (PCM, IMA_EFFECT)
            kind = PCM if effect else FLAC
            if (descriptor, kind, group, channels) != tuple(record[k] for k in ('descriptor', 'kind', 'group', 'channels')) or codec not in (FLAC, PCM, IMA, OPUS, IMA_EFFECT) or channels not in (1, 2):
                raise ValueError(f'Invalid catalog entry {descriptor:x}')
            target = target_effect if effect else target_music
            if codec != target and codec not in (FLAC, PCM):
                raise ValueError(f'Conversion requires the uncompressed effect or FLAC music source: {descriptor:x}')
            record['codec'] = effects_codec if effect else music_codec
            row[1] = (flags & ~11) | target
            for j, part in enumerate(record['parts']):
                field = 4 + j * 3
                offset, size, frames = row[field:field + 3]
                if (size, frames) != (part['bytes'], part['frames']):
                    raise ValueError(f'Part manifest mismatch {descriptor:x}/{j}')
                if not frames:
                    if offset or size:
                        raise ValueError('Malformed empty part')
                    continue
                if not header_size <= offset <= len(source) - size or not size:
                    raise ValueError(f'Part out of bounds {descriptor:x}/{j}')
                payload = source[offset:offset + size]
                if codec != target:
                    pcm = payload if effect else ffmpeg('-i', 'pipe:0', '-f', 's16le', 'pipe:1', data=payload)
                    if len(pcm) != frames * channels * 2 or hashlib.sha256(pcm).hexdigest() != part['pcm_sha256']:
                        raise ValueError(f'Source PCM mismatch {descriptor:x}/{j}')
                    if target == OPUS:
                        payload, reference = encode_opus(pcm, channels, frames)
                        part.update(reference)
                    else:
                        payload, part['pcm_sha256'] = encode_ima(pcm, channels, frames, wave_file)
                    part['bytes'] = len(payload)
                    stats, key = (effects, 'ima_bytes') if effect else (totals, packed_bytes_key)
                    stats['parts'] += 1
                    stats['frames'] += frames
                    stats['source_bytes'] += size
                    stats[key] += len(payload)
                    print(f'{descriptor:05x}/{j}: {size} -> {len(payload)} bytes, {frames} frames', flush=True)
                output.extend(bytes(-len(output) % PART_ALIGN))
                row[field:field + 2] = len(output), len(payload)
                output.extend(payload)
                output.extend(bytes(-len(output) % ALIGN))
            ROW.pack_into(output, at, *row)
    struct.pack_into('<I', output, 28, len(output))
    struct.pack_into('<I', output, 24, zlib.crc32(output[:header_size]))
    manifest.update(bytes=len(output), sha256=hashlib.sha256(output).hexdigest(), music_codec=music_codec,
                    effects_codec=effects_codec, transcode=totals, effects_transcode=effects)
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--music-codec', choices=('flac', 'ima_adpcm', 'ogg_opus'), default='ima_adpcm')
    parser.add_argument('--effects-codec', choices=('pcm16', 'ima_adpcm'), default='pcm16')
    args = parser.parse_args()
    if args.source.resolve() == args.output.resolve():
        parser.error('Use separate input and output paths')
    source = args.source.read_bytes()
    manifest = json.loads(args.source.with_suffix('.json').read_text())
    output = transcode(source, manifest, args.music_codec, args.effects_codec)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    tmp = args.output.with_suffix('.tmp')
    tmp.write_bytes(output)
    tmp.replace(args.output)
    args.output.with_suffix('.json').write_text(json.dumps(manifest, indent=2) + '\n')
    print(json.dumps(manifest['transcode'], indent=2))
    print(json.dumps(manifest['effects_transcode'], indent=2))


if __name__ == '__main__':
    main()
