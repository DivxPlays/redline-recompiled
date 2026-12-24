"""symrva.py EXE RVA...: name each RVA (function+offset, file:line) from the exe's PDB through dbghelp"""
import ctypes, sys
from ctypes import wintypes as W
exec(open(__file__.replace("symrva.py", "symaddr.py")).read().split("h = W.HANDLE")[0].split("exe, known")[0])
dbg = ctypes.WinDLL("dbghelp")
exec("class SYMBOL_INFO" + open(__file__.replace("symrva.py", "symaddr.py")).read().split("class SYMBOL_INFO")[1].split("h = W.HANDLE")[0])
h = W.HANDLE(0x1234)
dbg.SymSetOptions(0x10 | 0x2); dbg.SymInitialize(h, None, False)
dbg.SymLoadModuleEx.restype = ctypes.c_uint64
dbg.SymLoadModuleEx.argtypes = [W.HANDLE, W.HANDLE, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_uint64, W.DWORD, ctypes.c_void_p, W.DWORD]
BASE = 0x140000000
dbg.SymLoadModuleEx(h, None, sys.argv[1].encode(), None, BASE, 0x2000000, None, 0)
for a in (int(x, 16) for x in sys.argv[2:]):
    s = SYMBOL_INFO(); s.SizeOfStruct = ctypes.sizeof(SYMBOL_INFO) - 512; s.MaxNameLen = 511; disp = ctypes.c_uint64()
    if not dbg.SymFromAddr(h, ctypes.c_uint64(BASE + a), ctypes.byref(disp), ctypes.byref(s)): print(f"{a:X}: ?"); continue
    ln = LINE64(); ln.SizeOfStruct = ctypes.sizeof(LINE64); d2 = W.DWORD()
    where = f"{ln.FileName.decode()}:{ln.LineNumber}" if dbg.SymGetLineFromAddr64(h, ctypes.c_uint64(BASE + a), ctypes.byref(d2), ctypes.byref(ln)) else ""
    print(f"{a:X}: {s.Name.decode()}+{disp.value:X} {where}")
