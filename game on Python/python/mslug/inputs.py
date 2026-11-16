"""Сценарий ввода: строки `<кадр>[-<конец>] <кнопка>[+<кнопка>...]`, как у эталона."""

BUTTONS = {'up': ('p1', 1), 'down': ('p1', 2), 'left': ('p1', 4), 'right': ('p1', 8),
           'a': ('p1', 16), 'b': ('p1', 32), 'c': ('p1', 64), 'd': ('p1', 128),
           'p2up': ('p2', 1), 'p2down': ('p2', 2), 'p2left': ('p2', 4), 'p2right': ('p2', 8),
           'p2a': ('p2', 16), 'p2b': ('p2', 32), 'p2c': ('p2', 64), 'p2d': ('p2', 128),
           'start': ('start1', 1), 'start2': ('start2', 1), 'select': ('select1', 1),
           'coin': ('coin1', 1), 'coin2': ('coin2', 1), 'service': ('service', 1), 'test': ('test', 1)}
FIELDS = ('p1', 'p2', 'start1', 'start2', 'select1', 'select2', 'coin1', 'coin2', 'service', 'test')


class Script:
    def __init__(self, path):
        self.events = []
        for line in open(path):
            line = line.split('#')[0].split()
            if len(line) != 2:
                continue
            r, buttons = line
            if '-' in r:
                s, e = map(int, r.split('-'))
            else:
                s = int(r); e = s + 5
            self.events.append((s, e, [BUTTONS[b] for b in buttons.split('+')]))

    def apply(self, frame, board):
        for f in FIELDS:
            setattr(board, f, 0)
        for s, e, bs in self.events:
            if s <= frame <= e:
                for f, bit in bs:
                    setattr(board, f, getattr(board, f) | bit)
