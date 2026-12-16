#!/usr/bin/env python3
r"""
IDA Python Script for importing native handlers

Usage in IDA:
1. File > Script File... or Alt+F7
2. Select this script
3. It will prompt for the native_handlers.json file

Or run directly in IDA Python console:
    exec(open(r'C:\path\to\this\script.py').read())
"""

import json
import os

import ida_name
import idaapi
import idc


# The native entry points are not plain functions: the handler table holds a one-instruction jmp into
# the body, and the body itself may start with a push/lea/xchg/ret tail-jump. Only that first jmp is
# followed - going deeper lands in shared scattered fragments that several natives resolve to, so
# naming there would put one native's name on another's code.
def _direct_jump_target(insn):
    if insn.get_canon_mnem() != "jmp":
        return None
    op = insn.Op1
    if op.type in (idaapi.o_near, idaapi.o_far, idaapi.o_mem, idaapi.o_displ):
        return op.addr
    if op.type == idaapi.o_imm:
        return op.value
    return None


def _resolve(addr):
    """Return the target of the entry's direct jmp, if it has one."""
    insn = idaapi.insn_t()
    if idaapi.decode_insn(insn, addr) <= 0:
        return addr, False

    target = _direct_jump_target(insn)
    if target is None or not idaapi.is_mapped(target) or target == idaapi.BADADDR:
        return addr, False
    return target, True


def _name(addr, name):
    # SN_NOCHECK is deliberately not used as a fallback: many natives share one handler, and forcing
    # the name would move it off the first native and onto whichever alias came last.
    return bool(idaapi.set_name(addr, name, idaapi.SN_CHECK | idaapi.SN_AUTO))


def _set_proto(addr, name):
    try:
        idc.SetType(addr, f"void {name}(scrNativeCallContext* context)")
    except Exception:
        pass


def import_native_handlers(json_file=None):
    """
    Import native handlers from JSON dump into IDA

    Args:
        json_file: Path to native_handlers.json. If None, prompts user.
    """

    if json_file is None:
        # Ask user for file path
        json_file = idaapi.ask_file(
            False,
            "*.json",
            "Select native_handlers.json"
        )

        if not json_file:
            print("No file selected")
            return

    if not os.path.exists(json_file):
        print(f"File not found: {json_file}")
        return

    try:
        with open(json_file, 'r', encoding='utf-8') as f:
            handlers = json.load(f)
    except Exception as e:
        print(f"Error reading JSON file: {e}")
        return

    if not isinstance(handlers, list):
        print("Error: JSON must be an array of handlers")
        return

    # Get IDA's image base
    image_base = idaapi.get_imagebase()

    print(f"[+] Importing {len(handlers)} native handlers...")
    print(f"[+] Image base: 0x{image_base:X}")

    success_count = 0
    skip_count = 0
    error_count = 0

    for i, handler in enumerate(handlers):
        name = handler.get('name', f'handler_{i}')
        try:
            # RVA can be either an integer or a hex string
            rva = handler['rva']
            if isinstance(rva, str):
                rva = int(rva, 16)
            else:
                rva = int(rva)

            name = name.replace('::', '_').replace('<', '_').replace('>', '_')

            # Skip very short or invalid names
            if len(name) < 3:
                skip_count += 1
                continue

            # Add image base to RVA to get absolute address in IDA
            addr = image_base + rva

            # Check if address exists in IDA
            if not idaapi.is_mapped(addr):
                skip_count += 1
                continue

            # Check if this is a tail byte (part of another function)
            if idaapi.is_tail(idaapi.get_flags(addr)):
                skip_count += 1
                continue

            target, is_wrapper = _resolve(addr)

            if is_wrapper:
                # Name the entry as a wrapper, and the body as the native itself.
                if not _name(addr, name + "_JMP"):
                    print(f"  [!] Failed to set name {name}_JMP at 0x{addr:X}")
                    skip_count += 1
                    continue
                _set_proto(addr, name + "_JMP")
            else:
                target = addr

            if _name(target, name):
                _set_proto(target, name)
                success_count += 1
                if success_count % 500 == 0:
                    print(f"  [*] Named {success_count} functions...")
            else:
                print(f"  [!] Failed to name target {name} at 0x{target:X}")
                skip_count += 1

        except Exception as e:
            print(f"  [!] Error processing handler {i} ({name}): {type(e).__name__}: {e}")
            error_count += 1


    print(f"\n[+] Import Complete!")
    print(f"    Successfully named: {success_count}")
    print(f"    Skipped: {skip_count}")
    print(f"    Errors: {error_count}")


if __name__ == '__main__':
    # When run as a script
    import_native_handlers()
else:
    # When executed in IDA console
    import_native_handlers()
