"""Block replacement helper for the UI refactor.

    from rep import F
    f = F(path)
    f.between(start, end, new)   # replaces from the line holding `start` (unique)
                                 # through the first line after it holding `end`
    f.sub(old, new)              # exactly one occurrence
    f.suball(old, new, n)        # exactly n occurrences
    f.save()
"""
import io


class F:
    def __init__(self, path):
        self.path = path
        self.s = io.open(path, encoding='utf-8', newline='').read()
        self.crlf = '\r\n' in self.s
        if self.crlf:
            self.s = self.s.replace('\r\n', '\n')

    def sub(self, old, new):
        n = self.s.count(old)
        assert n == 1, (self.path, n, old[:70])
        self.s = self.s.replace(old, new)

    def suball(self, old, new, n):
        got = self.s.count(old)
        assert got == n, (self.path, got, n, old[:70])
        self.s = self.s.replace(old, new)

    def between(self, start, end, new, nth=1):
        """start/end are substrings of whole lines; both lines are replaced."""
        n = self.s.count(start)
        assert n >= nth, (self.path, n, start[:70])
        at = -1
        for _ in range(nth):
            at = self.s.index(start, at + 1)
        a = self.s.rfind('\n', 0, at) + 1
        e = self.s.index(end, at + len(start))
        b = self.s.index('\n', e) + 1
        self.s = self.s[:a] + new + self.s[b:]

    def save(self):
        out = self.s.replace('\n', '\r\n') if self.crlf else self.s
        io.open(self.path, 'w', encoding='utf-8', newline='').write(out)
