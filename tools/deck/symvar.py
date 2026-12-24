"""symvar.py EXE NAME...: each global's RVA and size from the exe's PDB through dbghelp"""
import ctypes, sys
from ctypes import wintypes as W
src = open(__file__.replace("symvar.py", "symaddr.py")).read()
dbg = ctypes.WinDLL("dbghelp")
exec("class SYMBOL_INFO" + src.split("class SYMBOL_INFO")[1].split("class LINE64")[0])
h = W.HANDLE(0x1234)
dbg.SymSetOptions(0x2); dbg.SymInitialize(h, None, False)
dbg.SymLoadModuleEx.restype = ctypes.c_uint64
dbg.SymLoadModuleEx.argtypes = [W.HANDLE, W.HANDLE, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_uint64, W.DWORD, ctypes.c_void_p, W.DWORD]
BASE = 0x140000000
dbg.SymLoadModuleEx(h, None, sys.argv[1].encode(), None, BASE, 0x2000000, None, 0)
for n in sys.argv[2:]:
    s = SYMBOL_INFO(); s.SizeOfStruct = ctypes.sizeof(SYMBOL_INFO) - 512; s.MaxNameLen = 511
    print(n, hex(s.Address - BASE), s.Size) if dbg.SymFromName(h, n.encode(), ctypes.byref(s)) else print(n, "?")
