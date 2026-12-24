"""symaddr.py EXE KNOWN_ADDR KNOWN_FUNC ADDR...: find the load base at which KNOWN_ADDR (a crash address from the
log) falls in KNOWN_FUNC, then name each ADDR (function+offset, file:line) from the exe's PDB through dbghelp"""
import ctypes, sys
from ctypes import wintypes as W

exe, known, known_fn, addrs = sys.argv[1], int(sys.argv[2], 16), sys.argv[3], [int(a, 16) for a in sys.argv[4:]]
dbg = ctypes.WinDLL("dbghelp")


class SYMBOL_INFO(ctypes.Structure):
    _fields_ = [("SizeOfStruct", W.ULONG), ("TypeIndex", W.ULONG), ("Reserved", ctypes.c_uint64 * 2),
                ("Index", W.ULONG), ("Size", W.ULONG), ("ModBase", ctypes.c_uint64), ("Flags", W.ULONG),
                ("Value", ctypes.c_uint64), ("Address", ctypes.c_uint64), ("Register", W.ULONG), ("Scope", W.ULONG),
                ("Tag", W.ULONG), ("NameLen", W.ULONG), ("MaxNameLen", W.ULONG), ("Name", ctypes.c_char * 512)]


class LINE64(ctypes.Structure):
    _fields_ = [("SizeOfStruct", W.DWORD), ("Key", ctypes.c_void_p), ("LineNumber", W.DWORD),
                ("FileName", ctypes.c_char_p), ("Address", ctypes.c_uint64)]


h = W.HANDLE(0x1234)
dbg.SymSetOptions(0x10 | 0x2)  # SYMOPT_LOAD_LINES | SYMOPT_UNDNAME
dbg.SymInitialize(h, None, False)
dbg.SymLoadModuleEx.restype = ctypes.c_uint64
dbg.SymLoadModuleEx.argtypes = [W.HANDLE, W.HANDLE, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_uint64, W.DWORD,
                                ctypes.c_void_p, W.DWORD]
BASE = 0x140000000
dbg.SymLoadModuleEx(h, None, exe.encode(), None, BASE, 0x2000000, None, 0)


def name(a):
    s = SYMBOL_INFO(); s.SizeOfStruct = ctypes.sizeof(SYMBOL_INFO) - 512; s.MaxNameLen = 511
    disp = ctypes.c_uint64()
    if not dbg.SymFromAddr(h, ctypes.c_uint64(a), ctypes.byref(disp), ctypes.byref(s)):
        return None, ""
    ln = LINE64(); ln.SizeOfStruct = ctypes.sizeof(LINE64); d2 = W.DWORD()
    where = f"{ln.FileName.decode()}:{ln.LineNumber}" if dbg.SymGetLineFromAddr64(h, ctypes.c_uint64(a), ctypes.byref(d2), ctypes.byref(ln)) else ""
    return s.Name.decode(), f"+{disp.value:X} {where}"


for b in range((known & ~0xFFFF) - 0x2000000, (known & ~0xFFFF) + 0x10000, 0x10000):
    n, _ = name(BASE + known - b)
    if n == known_fn:
        print(f"load base {b:X}")
        for a in addrs:
            n, rest = name(BASE + a - b)
            print(f"  {a:X}: {n} {rest}")
        break
else:
    print("no base puts", hex(known), "in", known_fn)
