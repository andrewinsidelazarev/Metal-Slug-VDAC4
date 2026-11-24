"""Exercise assembled E6 acknowledgements and fatal status recovery."""

import hashlib
import json
import struct

from check_evo_cache import Machine, ROOT


DETAIL = b'LOGIC TASK -2 STACK 16384'
TRANSPORT = b'E6 REPLY ERROR'


class FailureDisplayed(Exception):
    pass


class ScriptedAck(Machine):
    def __init__(self, f7, f3, send_fails=False):
        super().__init__()
        self.responses = {0xf7: f7, 0xf3: f3}
        self.send_fails = send_fails
        self.calls = []
        self.failed = None
        self.hooks = {
            'Proto_Send': self.send_graphics_reply,
            'Proto_SendEmpty': self.send_status_query,
            'WaitLong': self.wait,
            'Fail': self.fail_at_display,
        }
        self.put('BootStage', b'\x0c')
        self.put('GraphicsReply', b'\x3f\0\0')

    def send_graphics_reply(self):
        cpu = self.cpu
        assert cpu.a == 0x77 and cpu.bc == 3
        assert bytes(cpu.memory[cpu.hl:cpu.hl + cpu.bc]) == b'\x3f\0\0'
        self.calls.append(0x77)
        cpu.af = 1 if self.send_fails else 0

    def send_status_query(self):
        assert self.cpu.a == 0x73
        self.calls.append(0x73)
        self.cpu.af = 0

    def wait(self):
        command = self.cpu.a
        self.calls.append(command)
        payload = self.responses[command]
        if payload is None:
            self.cpu.af = 0xe001  # Actual WaitLong timeout result.
            return
        self.put('ProtoBuf', payload)
        self.put('ProtoRxLen', struct.pack('<H', len(payload)))
        self.cpu.af = command << 8

    def fail_at_display(self):
        addr = self.symbols['BootMessage']
        msg = int.from_bytes(self.cpu.memory[addr:addr + 2], 'little')
        stage = self.cpu.memory[self.symbols['BootStage']]
        text = bytes(self.cpu.memory[msg:msg + 91]).split(b'\0', 1)[0]
        self.failed = (stage, self.cpu.a, text)
        raise FailureDisplayed


def main():
    fatal = b'\xff\1\0\0\0\0' + DETAIL + b'\0'
    cases = (
        ('normal_ack', b'\1', None, False, None, [0x77, 0xf7]),
        ('stack_error_during_e6', b'\0', fatal, False, (12, 0xff, DETAIL), [0x77, 0xf7, 0x73, 0xf3]),
        ('send_failure_with_status', None, fatal, True, (12, 0xff, DETAIL), [0x77, 0x73, 0xf3]),
        ('rejected_ack_no_status', b'\0', None, False, (12, 0xe1, TRANSPORT), [0x77, 0xf7, 0x73, 0xf3]),
        ('timeout_no_status', None, None, False, (12, 0xe0, TRANSPORT), [0x77, 0xf7, 0x73, 0xf3]),
        ('short_fatal_status', b'\0', b'\xff', False, (12, 0xe1, TRANSPORT), [0x77, 0xf7, 0x73, 0xf3]),
        ('nonfatal_status', b'\0', b'\x01' + fatal[1:], False,
         (12, 0xe1, TRANSPORT), [0x77, 0xf7, 0x73, 0xf3]),
        ('malformed_positive_ack', b'\1\0', None, False,
         (12, 0xe1, TRANSPORT), [0x77, 0xf7, 0x73, 0xf3]),
    )
    results = []
    for name, f7, f3, send_fails, expected, calls in cases:
        machine = ScriptedAck(f7, f3, send_fails)
        try:
            machine.run('GraphicsSendReply')
        except FailureDisplayed:
            pass
        assert machine.failed == expected, (name, machine.failed, expected)
        assert machine.calls == calls, (name, machine.calls)
        result = {'case': name, 'calls': [f'{cmd:02X}' for cmd in calls]}
        if machine.failed:
            stage, code, message = machine.failed
            result.update(stage=f'{stage:02X}', code=f'{code:02X}', message=message.decode('ascii'))
        results.append(result)
    folder = ROOT / 'build/launcher'
    report = {
        'passed': True,
        'scope': 'assembled Z80 ACK handling and text capture with scripted LINK replies',
        'launcher_sha256': hashlib.sha256((folder / 'mslug_z80.bin').read_bytes()).hexdigest(),
        'cases': results,
    }
    text = json.dumps(report, indent=2) + '\n'
    (folder / 'evo-graphics-ack-report.json').write_text(text, encoding='utf-8')
    print(text, end='')


if __name__ == '__main__':
    main()
