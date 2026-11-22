# Names from the IDA database

`names.txt` and `comments.txt` come from an IDA database of the original
StreetLegal_Redline.exe (the unpatched executable; the engine's addresses
match it except where the GI build patched code). They were read out of the
.i64 with `tools/idb_names.py` and filtered to code addresses
(0x401000-0x5E7000): auto-generated names (sub_, loc_, string labels) and
plain argument-type comments (`; float`, `; this`) and jump-table and import-module labels are left out.

One line per address: `ADDRESS NAME` and `ADDRESS ; COMMENT`. `tools/lift.py`
puts them in the generated code as comments; nothing else depends on them.
