"""Random C programs with a reference interpreter.

A program is a small syntax tree. render() writes it as C and run()
interprets it with the target's rules: 8, 16, 32 and 64-bit integers, 16-bit
int, two's complement conversions. The interpreter shares nothing with the
compilers under test. Generated programs have no undefined or unspecified
behaviour:

- arithmetic that could overflow is done in the unsigned type
- shift counts and array indices are masked, divisors are forced nonzero
- expressions have no side effects. Calls are statements of their own
- loops have fixed bounds, and run() gives up on programs that take too long

The tree can be edited: check.py --reduce shrinks a failing program and asks the
interpreter for the new expected output.
"""
import random

U8, S8, U16, S16, U32, S32, U64, S64 = (8, 0), (8, 1), (16, 0), (16, 1), (32, 0), (32, 1), (64, 0), (64, 1)
TYPES, WEIGHTS = [U8, S8, U16, S16, U32, S32, U64, S64], [8, 2, 5, 2, 3, 1, 1, 1]
# Overflow checks on 64 bits would need wider multiplications than mcc51 has.
CHECKED = [U8, S8, U16, S16, U32, S32]


def cname(t):
    return f"{'' if t[1] else 'u'}int{t[0]}_t"


def wrap(t, v):
    v &= (1 << t[0]) - 1
    return v - (1 << t[0]) if t[1] and v >> (t[0] - 1) else v


def unsigned(t):
    return (t[0], 0)


def promote(t):
    return S16 if t[0] < 16 else t


def common(a, b):
    a, b = promote(a), promote(b)
    bits = max(a[0], b[0])
    return (bits, int(all(t[1] for t in (a, b) if t[0] == bits)))


class Node:
    """An expression (t is its type) or a statement (bodies holds its blocks)."""

    def __init__(self, kind, t=None, kids=(), bodies=(), **data):
        self.kind, self.t, self.kids, self.bodies = kind, t, list(kids), [list(b) for b in bodies]
        self.__dict__.update(data)


class Global:
    """init: a number, a list (array) or a dict (struct). t is None for structs."""

    def __init__(self, name, t, qual, init):
        self.name, self.t, self.qual, self.init = name, t, qual, init

    @property
    def const(self):
        return "const" in self.qual

    @property
    def generic(self):  # a generic pointer can reach it
        return not ("__idata" in self.qual or "__data" in self.qual or "volatile" in self.qual)


class Func:
    def __init__(self, name, ret, params):
        self.name, self.ret, self.params = name, ret, params  # (name, type, length): length for pointers
        self.locals, self.body = [], []
        self.result = None


class Program:
    def __init__(self):
        self.globals, self.funcs, self.tables, self.body, self.isr = [], [], [], [], False


FIELDS = {"a": (U8, 8), "b": (U16, 16), "c": (U32, 32), "d": (S8, 8), "e": (U8, 3), "f": (U8, 5), "g": (S16, 16)}
STRUCT = """struct rec {
    uint8_t a;
    uint16_t b;
    uint32_t c;
    int8_t d;
    uint8_t e : 3, f : 5;
    int16_t g;
};
"""
ARITH = {"+": lambda a, b: a + b, "-": lambda a, b: a - b, "*": lambda a, b: a * b,
         "&": lambda a, b: a & b, "|": lambda a, b: a | b, "^": lambda a, b: a ^ b}
COMPARE = {"<": lambda a, b: a < b, "<=": lambda a, b: a <= b, ">": lambda a, b: a > b, ">=": lambda a, b: a >= b,
           "==": lambda a, b: a == b, "!=": lambda a, b: a != b}


# ---- Rendering

SUFFIX = {8: "", 16: "", 32: "L", 64: "LL"}

def literal(t, v):
    return f"({cname(t)})0x{v & ((1 << t[0]) - 1):x}{SUFFIX[t[0]]}U"


def expr(e):
    k = [expr(x) for x in e.kids]
    if e.kind == "const":
        return f"({literal(e.t, e.value)})"
    if e.kind == "var":
        return e.name
    if e.kind == "index":
        return f"{e.name}[{k[0]} & {e.n - 1}]"
    if e.kind == "field":
        return f"{e.name}{'->' if e.pointer else '.'}{e.field}"
    if e.kind == "conv":
        return f"(({cname(e.t)}){k[0]})"
    c, u = cname(e.t), cname(unsigned(e.t))
    if e.kind == "arith":
        return f"(({c})(({u}){k[0]} {e.op} ({u}){k[1]}))"
    if e.kind == "shift":
        if e.op == "<<":
            return f"(({c})(({u}){k[0]} << ({k[1]} & {e.t[0] - 1})))"
        return f"(({c}){k[0]} >> ({k[1]} & {e.t[0] - 1}))"
    if e.kind == "divide":
        mask = f" & 0x{(1 << (e.t[0] - 1)) - 1:x}{SUFFIX[e.t[0]]}" if e.t[1] else ""
        return f"(({c}){k[0]} {e.op} ((({c}){k[1]}{mask}) | 1))"
    if e.kind == "compare":
        ct = cname(e.ct)
        return f"(({ct}){k[0]} {e.op} ({ct}){k[1]})"
    if e.kind == "logic":
        return f"({k[0]} {e.op} {k[1]})"
    if e.kind == "choose":
        return f"({k[0]} ? ({c}){k[1]} : ({c}){k[2]})"
    if e.kind == "not":
        return f"(!{k[0]})"
    if e.kind == "invert":
        return f"(({c})~({c}){k[0]})"
    raise ValueError(e.kind)


def stmts(body, pad):
    out = []
    for s in body:
        k = [expr(x) for x in s.kids]
        i, b = pad + "    ", [stmts(x, pad + "    ") for x in s.bodies]
        if s.kind == "assign":
            line = f"{k[0]} = {k[1]};"
        elif s.kind == "update":
            line = f"{k[0]} {s.op}= ({cname(s.kids[0].t)}){k[1]};"
        elif s.kind == "step":
            line = f"{k[0]}{s.op};"
        elif s.kind == "if":
            line = f"if ({k[0]}) {{\n{b[0]}{pad}}}" + (f" else {{\n{b[1]}{pad}}}" if s.bodies[1] else "")
        elif s.kind == "loop":
            c = cname(s.t)
            line = {"up": f"for ({c} {s.name} = 0; {s.name} < {s.n}; {s.name}++) {{\n{b[0]}{pad}}}",
                    "down": f"for ({c} {s.name} = {s.n}; {s.name}--;) {{\n{b[0]}{pad}}}",
                    "do": f"{{\n{i}{c} {s.name} = 0;\n{i}do {{\n{b[0]}{i}}} while (++{s.name} != {s.n});\n{pad}}}"}[s.form]
        elif s.kind in ("break", "continue"):
            line = f"{s.kind};"
        elif s.kind == "switch":
            line = f"switch ((uint8_t)({k[0]} & 7)) {{\n"
            for n, (label, falls) in enumerate(s.cases):
                line += f"{pad}{'default' if label is None else f'case {label}'}:\n{b[n]}"
                line += "" if falls else f"{i}break;\n"
            line += pad + "}"
        elif s.kind == "call":
            args = []
            for a in s.args:
                if isinstance(a, int):
                    args.append(k[a])
                elif a[2] is None:
                    args.append(f"(struct rec *)&{a[0]}")
                else:
                    args.append(f"(const {cname(a[2])} *)&{a[0]}[{a[1]}]" if not a[3] else a[0])
            f = s.func if s.table is None else f"{s.table}[{k[s.pick]} & 1]"
            line = f"{k[0]} = ({cname(s.kids[0].t)}){f}({', '.join(args)});"
        elif s.kind == "overflow":
            t = cname(s.t)
            line = (f"{{\n{i}{t} r;\n{i}{k[0]} = __builtin_{s.op}_overflow(({cname(s.a)}){k[2]}, ({cname(s.b)}){k[3]}, &r);\n"
                    f"{i}{k[1]} = r;\n{pad}}}")
        elif s.kind == "copy":
            line = f"{s.to} = {s.source};"
        elif s.kind == "return":
            line = f"return {k[0]};"
        elif s.kind == "report":
            line = f"report((uint32_t){k[0]});"
            if s.kids[0].t[0] == 64:
                line = f"report((uint32_t)({k[0]} >> 32));\n{pad}" + line
        else:
            raise ValueError(s.kind)
        out.append(f"{pad}{line}\n")
    return "".join(out)


def signature(f):
    ps = []
    for name, t, n in f.params:
        ps.append(f"struct rec *{name}" if t is None else f"const {cname(t)} *{name}" if n else f"{cname(t)} {name}")
    return f"static {cname(f.ret)} {f.name}({', '.join(ps) or 'void'})"


def walk(body):
    for s in body:
        yield s
        for b in s.bodies:
            yield from walk(b)


def names_in(body):
    out = set()

    def visit(e):
        out.add(getattr(e, "name", None))
        for k in e.kids:
            visit(k)
    for s in walk(body):
        visit(s)
        out |= {getattr(s, x, None) for x in ("func", "table", "to", "source")}
        out |= {a[0] for a in getattr(s, "args", ()) if not isinstance(a, int)}
    return out


def render(p):
    # Only what main reaches.
    used, work = set(), [p.body]
    tables, funcs = {t[0]: t[1] for t in p.tables}, {f.name: f for f in p.funcs}
    while work:
        for n in names_in(work.pop()) - used:
            used.add(n)
            for f in tables.get(n, [n]):
                if f in funcs:
                    used.add(f)
                    fn = funcs[f]
                    work.append(fn.body + [Node("return", kids=[fn.result])] +
                                [Node("return", kids=[e]) for _, _, e in fn.locals])
    out = ['#include "sim.h"\n', STRUCT if any(g.t is None and g.name in used for g in p.globals) else ""]
    for g in p.globals:
        if g.name not in used:
            continue
        q = g.qual + " " if g.qual else ""
        if g.t is None:
            out.append(f"{q}struct rec {g.name} = {{" +
                       ", ".join(literal(FIELDS[k][0], v) for k, v in g.init.items()) + "};\n")
        elif isinstance(g.init, list):
            out.append(f"{q}{cname(g.t)} {g.name}[{len(g.init)}] = {{{', '.join(literal(g.t, v) for v in g.init)}}};\n")
        else:
            out.append(f"{q}{cname(g.t)} {g.name} = {literal(g.t, g.init)};\n")
    out.append("\nstatic __attribute__((noinline)) void report(uint32_t v) {\n    sim_hex32(v);\n    sim_putc('\\n');\n}\n")
    if p.isr:
        out.append(ISR)
    for f in p.funcs:
        if f.name in used:
            body = "".join(f"    {cname(t)} {n} = {expr(e)};\n" for n, t, e in f.locals)
            out.append(f"\n{signature(f)} {{\n{body}{stmts(f.body, '    ')}    return {expr(f.result)};\n}}\n")
        for name, members in p.tables:
            if name in used and members[-1] == f.name:
                ps = ", ".join(cname(t) for _, t, _ in f.params)
                out.append(f"\nstatic {cname(f.ret)} (*const {name}[])({ps}) = {{{', '.join(members)}}};\n")
    out.append("\nvoid main(void) {\n" + ("    start_timer();\n" if p.isr else "") + stmts(p.body, "    ") +
               ("    EA_ = 0;\n    report(ticks != 0);\n" if p.isr else "") + "    sim_exit();\n}\n")
    return "".join(out)


# A handler at changing intervals that uses every register, the helpers and
# a function shared with nothing else. It must not disturb the main line.
ISR = """
__sfr __at(0x89) TMOD_;
__sfr __at(0x8a) TL0_;
__sfr __at(0x8c) TH0_;
__sbit __at(0x8c) TR0_;
__sbit __at(0xa9) ET0_;
__sbit __at(0xaf) EA_;
static volatile uint32_t ticks;
static uint16_t noise = 0xace1;
static uint16_t left = 5000; // so that a slow program still finishes
static __xdata uint8_t trail[8];
void tick(void) __interrupt(1) {
    TR0_ = 0;
    noise = (noise >> 1) ^ (-(noise & 1) & 0xb400);
    ticks = ticks * 3 + noise / 7u + 1;
    if (!ticks) ticks = 1;
    trail[noise & 7] += (uint8_t)(ticks >> 13);
    TL0_ = (uint8_t)noise;
    TH0_ = 0xf8 | (noise >> 13);
    if (--left) TR0_ = 1;
}
static void start_timer(void) {
    TMOD_ = 1;
    TH0_ = 0xff;
    ET0_ = 1;
    EA_ = 1;
    TR0_ = 1;
}
"""


# ---- Interpretation

class TooLong(Exception):
    pass


class Leave(Exception):
    def __init__(self, kind, value=None):
        self.kind, self.value = kind, value


class Machine:
    def __init__(self, p, budget=6000):
        self.p, self.budget, self.out = p, budget, []
        self.g = {g.name: g.init.copy() if isinstance(g.init, (list, dict)) else g.init for g in p.globals}
        self.funcs = {f.name: f for f in p.funcs}
        self.tables = dict(p.tables)

    def ev(self, e, env):
        k = e.kids
        if e.kind == "const":
            return e.value
        if e.kind == "var":
            return env[e.name] if e.name in env else self.g[e.name]
        if e.kind == "index":
            i = self.ev(k[0], env) & (e.n - 1)
            if e.name in env:
                name, off = env[e.name]
                return self.g[name][off + i]
            return self.g[e.name][i]
        if e.kind == "field":
            return self.g[env[e.name][0] if e.pointer else e.name][e.field]
        a = self.ev(k[0], env)
        if e.kind == "conv":
            return wrap(e.t, a)
        if e.kind == "not":
            return int(a == 0)
        if e.kind == "invert":
            return wrap(e.t, ~wrap(e.t, a))
        if e.kind == "logic":
            if e.op == "&&":
                return int(a != 0 and self.ev(k[1], env) != 0)
            return int(a != 0 or self.ev(k[1], env) != 0)
        if e.kind == "choose":
            return wrap(e.t, self.ev(k[1] if a else k[2], env))
        b = self.ev(k[1], env)
        if e.kind == "arith":
            return wrap(e.t, ARITH[e.op](a, b))
        if e.kind == "compare":
            return int(COMPARE[e.op](wrap(e.ct, a), wrap(e.ct, b)))
        a, bits = wrap(e.t, a), e.t[0]
        if e.kind == "shift":
            n = b & (bits - 1)
            return wrap(e.t, a << n if e.op == "<<" else a >> n)
        assert e.kind == "divide"
        b = wrap(e.t, b)
        b = (b & ((1 << (bits - 1)) - 1) if e.t[1] else b) | 1
        q = abs(a) // b * (-1 if a < 0 else 1)
        return q if e.op == "/" else a - q * b

    def store(self, lv, v, env):
        v = wrap(lv.t, v)
        if lv.kind == "var":
            (env if lv.name in env else self.g)[lv.name] = v
        elif lv.kind == "index":
            self.g[lv.name][self.ev(lv.kids[0], env) & (lv.n - 1)] = v
        else:
            bits = FIELDS[lv.field][1]
            self.g[env[lv.name][0] if lv.pointer else lv.name][lv.field] = v & ((1 << bits) - 1) if not lv.t[1] else v

    def call(self, f, args):
        env = {name: a if n or t is None else wrap(t, a) for (name, t, n), a in zip(f.params, args)}
        for name, t, e in f.locals:
            env[name] = wrap(t, self.ev(e, env))
        try:
            self.block(f.body, env)
        except Leave as r:
            assert r.kind == "return"
            return wrap(f.ret, r.value)
        return wrap(f.ret, self.ev(f.result, env))

    def block(self, body, env):
        for s in body:
            self.budget -= 1
            if self.budget < 0:
                raise TooLong
            k = s.kids
            if s.kind == "assign":
                self.store(k[0], self.ev(k[1], env), env)
            elif s.kind == "update":
                a, b = self.ev(k[0], env), wrap(k[0].t, self.ev(k[1], env))
                self.store(k[0], ARITH[s.op](a, b), env)
            elif s.kind == "step":
                self.store(k[0], self.ev(k[0], env) + (1 if s.op == "++" else -1), env)
            elif s.kind == "if":
                self.block(s.bodies[0 if self.ev(k[0], env) else 1], env)
            elif s.kind == "loop":
                for i in range(s.n - 1, -1, -1) if s.form == "down" else range(s.n):
                    env[s.name] = i
                    try:
                        self.block(s.bodies[0], env)
                    except Leave as r:
                        if r.kind == "return":
                            raise
                        if r.kind == "break":
                            break
            elif s.kind in ("break", "continue"):
                raise Leave(s.kind)
            elif s.kind == "switch":
                v = self.ev(k[0], env) & 7
                labels = [c[0] for c in s.cases]
                at = labels.index(v) if v in labels else labels.index(None) if None in labels else len(labels)
                while at < len(labels):
                    self.block(s.bodies[at], env)
                    if not s.cases[at][1]:
                        break
                    at += 1
            elif s.kind == "call":
                args = [self.ev(k[a], env) if isinstance(a, int) else (a[0], a[1]) for a in s.args]
                name = s.func if s.table is None else self.tables[s.table][self.ev(k[s.pick], env) & 1]
                self.store(k[0], self.call(self.funcs[name], args), env)
            elif s.kind == "overflow":
                a, b = wrap(s.a, self.ev(k[2], env)), wrap(s.b, self.ev(k[3], env))
                r = {"add": a + b, "sub": a - b, "mul": a * b}[s.op]
                self.store(k[0], int(wrap(s.t, r) != r), env)
                self.store(k[1], wrap(s.t, r), env)
            elif s.kind == "copy":
                self.g[s.to] = self.g[s.source].copy()
            elif s.kind == "return":
                raise Leave("return", self.ev(k[0], env))
            elif s.kind == "report":
                v = self.ev(k[0], env)
                if s.kids[0].t[0] == 64:
                    self.out.append(f"{v >> 32 & 0xffffffff:08x}")
                self.out.append(f"{v & 0xffffffff:08x}")


def run(p):
    """The lines the program prints. Raises TooLong."""
    m = Machine(p)
    m.block(p.body, {})
    if p.isr:
        m.out.append("00000001")
    return m.out


# ---- Generation

class Generator:
    def __init__(self, seed):
        self.r = random.Random(seed)
        self.p, self.names = Program(), 0

    def name(self, prefix):
        self.names += 1
        return f"{prefix}{self.names}"

    def type(self):
        return self.r.choices(TYPES, WEIGHTS)[0]

    def value(self, t):
        r = self.r
        return wrap(t, r.choice([0, 1, 2, 5, 0x7f, 0x80, 0xff, 0x100, 0x7fff, 0x8000, 0xffff, 0x10000, 0x7fffffff,
                                 0x80000000, 0xffffffff, 1 << 32, 1 << 63, (1 << 64) - 1, r.getrandbits(8),
                                 r.getrandbits(16), r.getrandbits(32), r.getrandbits(64)]))

    def const(self, t):
        return Node("const", t, value=self.value(t))

    def places(self, scope, write):
        """Scalars, elements and fields an expression can read or a statement can write."""
        out = [Node("var", t, name=n) for n, t in scope["vars"] if not (write and n in scope["fixed"])]
        for g in self.p.globals:
            if write and g.const:
                continue
            if g.t is None:
                out += [Node("field", FIELDS[f][0], name=g.name, field=f, pointer=False) for f in self.r.sample("abcdefg", 2)]
            elif isinstance(g.init, list):
                out.append(Node("index", g.t, [None], name=g.name, n=len(g.init)))
            else:
                out.append(Node("var", g.t, name=g.name))
        for n, t, size in scope["pointers"]:
            if t is None:
                out += [Node("field", FIELDS[f][0], name=n, field=f, pointer=True) for f in self.r.sample("abcdefg", 3)]
            elif not write:
                out += [Node("index", t, [None], name=n, n=size)] * 2
        return out

    def place(self, scope, write=False, depth=1, ok=lambda t: True):
        c = [x for x in self.places(scope, write) if ok(x.t)]
        if not c:
            return None
        # Recently declared names are the interesting ones.
        x = self.r.choice(c)
        if x.kind == "index":
            x = Node("index", x.t, [self.expr(scope, min(depth, 1))], name=x.name, n=x.n)
        return x

    def conv(self, e, t):
        return e if e.t == t else Node("conv", t, [e])

    def expr(self, scope, depth):
        r = self.r
        if depth <= 0 or r.random() < 0.15:
            return self.const(self.type()) if r.random() < 0.2 else self.place(scope, depth=depth - 1) or self.const(U8)
        kind = r.choices(["arith", "shift", "divide", "compare", "logic", "choose", "not", "invert", "conv"],
                         [42, 14, 7, 12, 5, 7, 2, 4, 7])[0]
        a = self.expr(scope, depth - 1)
        if kind == "not":
            return Node(kind, S16, [a])
        if kind == "invert":
            return Node(kind, promote(a.t), [a])
        if kind == "conv":
            return self.conv(a, self.type())
        b = self.const(U8) if kind == "shift" and r.random() < 0.6 else self.expr(scope, depth - 1)
        if kind == "arith":
            return Node(kind, common(a.t, b.t), [a, b], op=r.choice("+++--*&|^"))
        if kind == "shift":
            return Node(kind, promote(a.t), [a, b], op=r.choice(["<<", ">>"]))
        if kind == "divide":
            return Node(kind, common(a.t, b.t), [a, b], op=r.choice("/%"))
        if kind == "compare":
            return Node(kind, S16, [a, b], op=r.choice(list(COMPARE)), ct=common(a.t, b.t))
        if kind == "logic":
            return Node(kind, S16, [a, b], op=r.choice(["&&", "||"]))
        c = self.expr(scope, depth - 1)
        return Node(kind, common(b.t, c.t), [a, b, c])

    def call(self, scope):
        """A call of an earlier function or, sometimes, through a table."""
        r, table, pick = self.r, None, None
        plain = [f for f in self.p.funcs if f not in scope["avoid"]]
        if not plain:
            return None
        f = r.choice(plain)
        kids = [self.place(scope, write=True)]
        if kids[0] is None:
            return None
        if kids[0].kind == "index":
            # The callee may change what an index depends on, and C does not
            # say whether the index is computed before or after the call.
            kids[0].kids = [self.const(U8)]
        if self.p.tables and scope["tables"] and r.random() < 0.4:
            table, members = r.choice(self.p.tables)
            f = next(x for x in self.p.funcs if x.name == members[0])
            pick = len(kids)
            kids.append(self.expr(scope, 1))
        args = []
        for _, t, n in f.params:
            if t is None:
                structs = [g for g in self.p.globals if g.t is None and g.generic and not g.const]
                args.append((r.choice(structs).name, 0, None, False))
            elif n:
                arrays = [g for g in self.p.globals if isinstance(g.init, list) and g.t == t and g.generic
                          and len(g.init) >= n]
                g = r.choice(arrays)
                args.append((g.name, r.choice([0, len(g.init) - n]), t, False))
            else:
                args.append(len(kids))
                kids.append(self.conv(self.expr(scope, 2), t))
        return Node("call", kids=kids, args=args, func=f.name, table=table, pick=pick)

    def statement(self, scope, depth):
        r = self.r
        kinds = {"assign": 30, "update": 14, "step": 7, "if": 14 * (depth > 0), "loop": 12 * (depth > 0),
                 "switch": 5 * (depth > 0), "call": 9, "overflow": 4, "copy": 2, "exit": 4 * scope["loop"],
                 "return": 2 * scope["nested"]}
        kind = r.choices(list(kinds), list(kinds.values()))[0]
        inner = dict(scope, nested=1)
        if kind == "assign":
            lv = self.place(scope, write=True)
            return lv and Node(kind, kids=[lv, self.conv(self.expr(scope, 3), lv.t)])
        if kind in ("update", "step"):
            # Signed counters could overflow.
            lv = self.place(scope, write=True, ok=lambda t: not t[1])
            if lv is None:
                return None
            if kind == "step":
                return Node(kind, kids=[lv], op=r.choice(["++", "--"]))
            return Node(kind, kids=[lv, self.expr(scope, 2)], op=r.choice("+-&|^"))
        if kind == "if":
            return Node(kind, kids=[self.expr(scope, 2)],
                        bodies=[self.block(inner, depth - 1), self.block(inner, depth - 1) if r.random() < 0.5 else []])
        if kind == "loop":
            n = self.name("i")
            inner.update(vars=scope["vars"] + [(n, U8)], fixed=scope["fixed"] | {n}, loop=1)
            t = r.choice([U8, U8, U16])
            inner["vars"][-1] = (n, t)
            return Node(kind, t, bodies=[self.block(inner, depth - 1)], name=n, n=r.randrange(1, 8),
                        form=r.choice(["up", "up", "down", "do"]))
        if kind == "switch":
            labels = sorted(r.sample(range(8), r.randrange(2, 7))) + r.choice([[], [None]])
            inner["loop"] = 0  # break would leave the switch
            return Node(kind, kids=[self.expr(scope, 2)], bodies=[self.block(inner, depth - 1) for _ in labels],
                        cases=[(x, r.random() < 0.2) for x in labels])
        if kind == "call":
            return self.call(scope)
        if kind == "overflow":
            flag, to = self.place(scope, write=True), self.place(scope, write=True)
            # Half of them mix types: Clang then computes in 9, 17 or 33 bits.
            t = r.choice(CHECKED)
            a, b = (r.choice(CHECKED), r.choice(CHECKED)) if r.random() < 0.5 else (t, t)
            return flag and to and Node(kind, t, [flag, to, self.expr(scope, 2), self.expr(scope, 2)],
                                        op=r.choice(["add", "sub", "mul"]), a=a, b=b)
        if kind == "copy":
            structs = [g.name for g in self.p.globals if g.t is None]
            to = [g.name for g in self.p.globals if g.t is None and not g.const]
            return to and Node(kind, to=r.choice(to), source=r.choice(structs))
        if kind == "exit":
            return Node("if", kids=[self.expr(scope, 2)], bodies=[[Node(r.choice(["break", "continue"]))], []])
        return Node("if", kids=[self.expr(scope, 2)], bodies=[[Node("return", kids=[self.expr(scope, 2)])], []])

    def block(self, scope, depth):
        out = [self.statement(scope, depth) for _ in range(self.r.randrange(1, 4))]
        return [s for s in out if s]

    def function(self, name, tables, fixed=None):
        r = self.r
        params = fixed
        if params is None:
            params = [(self.name("p"), self.type(), 0) for _ in range(r.choice([0, 1, 1, 2, 2, 3, 4, 6, 9]))]
            arrays = [g for g in self.p.globals if isinstance(g.init, list) and g.generic]
            if arrays and r.random() < 0.5:
                g = r.choice(arrays)
                params.insert(0, (self.name("q"), g.t, r.choice([4, len(g.init)])))
            if any(g.t is None and g.generic and not g.const for g in self.p.globals) and r.random() < 0.3:
                params.insert(0, (self.name("s"), None, 0))
        f = Func(name, U16 if fixed else self.type(), params)
        scope = {"vars": [(n, t) for n, t, k in params if t and not k], "fixed": set(), "loop": 0, "nested": 0,
                 "pointers": [x for x in params if x[1] is None or x[2]], "tables": tables, "avoid": []}
        for _ in range(r.randrange(0, 4)):
            t = self.type()
            f.locals.append((self.name("v"), t, self.conv(self.expr(scope, 1), t)))
            scope["vars"] = scope["vars"] + [f.locals[-1][:2]]
        f.body = self.block(scope, 2) + self.block(scope, 2)
        f.result = self.conv(self.expr(scope, 3), f.ret)
        self.p.funcs.append(f)

    def program(self):
        r, p = self.r, self.p
        internal = 0  # bytes asked for in internal RAM
        for _ in range(r.randrange(5, 10)):
            t = self.type()
            q = r.choice(["", "", "volatile", "volatile", "static", "__xdata", "__data", "__idata", "__idata volatile",
                          "__code const", "static const"])
            size = r.choice([0, 0, 0, 4, 8, 8, 16])
            if "data" in q and "x" not in q:
                size = min(size, 4)
                internal += max(1, size) * t[0] // 8
                if internal > 20:
                    q = "volatile"
            init = [self.value(t) for _ in range(size)] if size else self.value(t)
            p.globals.append(Global(self.name("g"), t, q, init))
        for _ in range(r.choice([0, 1, 2])):
            init = {k: self.value(t) & ((1 << bits) - 1) if bits < 8 else self.value(t) for k, (t, bits) in FIELDS.items()}
            p.globals.append(Global(self.name("r"), None, r.choice(["", "volatile", "static", "__xdata"]), init))
        if r.random() < 0.5:
            # Address-taken functions make no indirect calls, so no type-matched cycle can form.
            for n in ("t1", "t2"):
                self.function(n, False, [(self.name("p"), U8, 0), (self.name("p"), U16, 0)])
            p.tables.append(("table", ["t1", "t2"]))
        for i in range(r.randrange(2, 6)):
            self.function(f"f{i}", bool(p.tables))
        scope = {"vars": [], "fixed": set(), "loop": 0, "nested": 0, "pointers": [], "tables": True, "avoid": []}
        for _ in range(r.randrange(4, 9)):
            s = self.call(scope)
            if s:
                p.body += [s, Node("report", kids=[s.kids[0]])]
        for g in p.globals:  # the final state
            if g.const:
                continue
            if g.t is None:
                p.body += [Node("report", kids=[Node("field", t, name=g.name, field=k, pointer=False)])
                           for k, (t, _) in FIELDS.items()]
            elif isinstance(g.init, list):
                p.body += [Node("report", kids=[Node("index", g.t, [Node("const", U8, value=i)], name=g.name, n=len(g.init))])
                           for i in range(len(g.init))]
            else:
                p.body.append(Node("report", kids=[Node("var", g.t, name=g.name)]))
        p.isr = r.random() < 0.35
        return p


def generate(seed):
    """The program for a seed and its expected output."""
    for attempt in range(1000):
        p = Generator(f"{seed}.{attempt}").program()
        try:
            return p, run(p)
        except TooLong:
            pass
    raise RuntimeError(f"no program for seed {seed}")
