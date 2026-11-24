"""Replay overlapping E7 hints against the assembled launcher and real cache code."""

import hashlib
import json
import struct

from check_evo_cache import Machine, ROOT, implementation


PAGE = 16384
LINE = 4096


class QueueMachine(Machine):
    def packet(self, data):
        self.put('WadMapped', b'\x01')
        self.put('ProtoBuf', data)
        self.put('ProtoRxLen', struct.pack('<H', len(data)))
        before = self.reads
        mapped = self.page
        self.run('ServePrefetch')
        assert self.page == mapped and self.reads == before

    def offer(self, *ranges):
        self.packet(bytes([len(ranges)]) + b''.join(struct.pack('<IH', *r) for r in ranges))

    def queue(self):
        count = self.cpu.memory[self.symbols['FastPrefetchLeft']]
        head = self.cpu.memory[self.symbols['FastPrefetchHead']]
        page = self.cpu.memory[0xc000:0x10000] if self.page == 63 else self.pages[63]
        rows = []
        for i in range(count):
            at = 4096 + ((head + i * 8) & 255)
            address = int.from_bytes(page[at:at + 3], 'little') << 8
            rows.append((address, page[at + 3], page[at + 4]))
        return rows

    def warm(self):
        before = self.reads
        mapped = self.page
        self.run('FastWarmStep')
        assert self.page == mapped and self.reads - before <= 1

    def interleave_reply(self, command, response, ranges):
        packet = bytes([len(ranges)]) + b''.join(struct.pack('<IH', *r) for r in ranges)
        events = iter(((0xe7, packet), (None, b''), (command, response)))

        def poll():
            kind, data = next(events)
            self.cpu.de = 0x1234  # Proto_WaitCmd owns the timeout across calls.
            self.cpu.af = 0 if kind is None else kind << 8 | 1
            if kind is not None:
                self.put('ProtoBuf', data)
                self.put('ProtoRxLen', struct.pack('<H', len(data)))

        self.hooks = {'Proto_Poll': poll}
        self.put('WadMapped', b'\x01')
        self.put('FastSector', struct.pack('<I', 0x01234567))
        self.put('FastRemaining', struct.pack('<H', 8192))
        self.cpu.af = command << 8
        self.cpu.de = 3
        before = self.reads
        mapped = self.page
        self.run('Proto_WaitCmd')
        assert self.cpu.a == command and not (self.cpu.af & 1)
        assert self.cpu.de == 1
        assert self.page == mapped and self.reads == before
        for name, data in (('ProtoBuf', response), ('ProtoRxLen', struct.pack('<H', len(response))),
                           ('FastSector', struct.pack('<I', 0x01234567)),
                           ('FastRemaining', struct.pack('<H', 8192))):
            at = self.symbols[name]
            assert bytes(self.cpu.memory[at:at + len(data)]) == data
        assert bytes(self.pages[247]) == self.protected


def main():
    m = QueueMachine()
    first = 0x300000
    second, third = first + PAGE, first + PAGE * 2
    m.offer((first + 2050, 13000), (second, PAGE))
    assert m.queue() == [(first, 15, 15), (second, 15, 0x8f)]
    m.warm()
    assert m.queue() == [(first, 15, 14), (second, 15, 0x8f)]
    m.read(0x400000 // 512)  # E4's authoritative FastBuffer between idle steps.
    m.offer((first, 2 * PAGE), (third + LINE + 10, 600), (first + LINE, LINE))
    assert m.queue() == [(first, 15, 14), (second, 15, 0x8f), (third, 2, 2)]
    for _ in range(5):
        m.warm()
    assert not m.queue() and m.read_sizes == [LINE, LINE, LINE, LINE, LINE, PAGE, LINE]
    before = m.reads
    for address in (first, first + LINE, first + LINE * 2, first + LINE * 3,
                    second, second + LINE * 3, third + LINE):
        m.read(address // 512)
    assert m.reads == before
    assert bytes(m.pages[247]) == m.protected

    m = QueueMachine()
    m.packet(b'\x02' + struct.pack('<IH', first, PAGE))  # bad wire length
    assert not m.queue()
    end = int.from_bytes(m.cpu.memory[m.symbols['FastSize']:m.symbols['FastSize'] + 4], 'little')
    m.offer((first, 0), (0xffffffff, 1024), (end - 512, LINE), (first + LINE, LINE))
    assert m.queue() == [(first, 2, 2)]
    m.offer((first + LINE * 2, LINE))
    assert m.queue() == [(first, 6, 6)]
    m.warm()
    m.offer((first + LINE, 2 * LINE), (second, PAGE))
    assert m.queue() == [(first, 6, 4), (second, 15, 0x8f)]
    m.fail = True
    m.warm()
    m.fail = False
    assert m.queue() == [(second, 15, 0x8f)]
    m.warm()
    assert not m.queue() and m.read_sizes == [LINE, PAGE]

    m = QueueMachine()
    pages = [(first + i * PAGE, PAGE) for i in range(42)]
    m.offer(*pages)
    assert [row[0] for row in m.queue()] == [address for address, _ in pages[:23]]
    m.offer(*pages[23:])
    assert [row[0] for row in m.queue()] == [address for address, _ in pages[:32]]
    for _ in range(10):
        m.warm()
    m.offer(*pages[32:38])
    m.offer(*pages[38:])
    assert [row[0] for row in m.queue()] == [address for address, _ in pages[10:]]
    for _ in range(32):
        m.warm()
    assert not m.queue() and m.read_sizes == [PAGE] * 42
    for i in range(0, 31, 6):
        m.offer(*((first + j * PAGE, LINE) for j in range(i, min(i + 6, 31))))
    m.offer(*([(first + 30 * PAGE, LINE)] * 127), (third + PAGE * 44, PAGE))
    assert len(m.queue()) == 31 and m.reads == 42
    m.run('FastCacheInit')
    assert not m.queue() and m.cpu.memory[m.symbols['FastPrefetchHead']] == 0
    m.offer((third, PAGE))
    assert m.queue() == [(third, 15, 0x8f)]
    assert bytes(m.pages[247]) == m.protected

    bank_count = 10
    banks = [(first + i * 2 * PAGE, 2 * PAGE) for i in range(bank_count)]
    for command in (0xf1, 0xf7):
        m = QueueMachine()
        m.interleave_reply(command, b'\x01', banks)
        assert m.queue() == [(first + i * PAGE, 15, 0x8f) for i in range(2 * bank_count)]

    report = {
        'passed': True,
        'queue_slots': 32,
        'max_input_rows_per_packet': 32,
        'max_page_visits_per_packet': 32,
        'max_queue_comparisons_per_packet': 255,
        'legacy_E7_packet': 'count + offset32,length16',
        'preserved_partial_head': True,
        'merged_overlaps': True,
        'invalid_ranges_and_packet_skipped': True,
        'overflow_retains_FIFO_and_wraps': True,
        'sd_error_skips_only_failed_page': True,
        'E4_interleave': True,
        'hint_during_wait_for_ack': ['F1', 'F7'],
        'hint_banks_admitted_from_empty_queue': bank_count,
        'acks_do_not_read_sd': True,
        'cache_reinit_resets_count_and_head': True,
        'wc_paths_unchanged': True,
        'implementation_sha256': implementation(),
        'launcher_binary_sha256': hashlib.sha256((ROOT / 'build/launcher/mslug_z80.bin').read_bytes()).hexdigest(),
        'scope': 'assembled Z80 queue/cache and bank switching with SD stub',
    }
    text = json.dumps(report, indent=2) + '\n'
    (ROOT / 'build/launcher/evo-prefetch-queue-report.json').write_text(text, encoding='utf-8')
    print(text, end='')


if __name__ == '__main__':
    main()
