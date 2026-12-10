"""Checks, on every supported build, what the NpToolkit2 trophy requests of src/runtime_np_toolkit2.c depend on.

UnityNpToolkit2.prx (read only): exactly one Trophy::unlock and one Trophy::registerTrophyPack call, each preceded by the
request constructor, the caller-field copy (user at +8) and, for unlock, the trophy id stored at the layout the runtime reads;
the request slots have the sizes the runtime clears. The game's boot image (read only, when present): the trophy function
and service type values the runtime writes into the requests, and the C# unlock call that builds them. Nothing is executed.
"""
import re
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(Path(__file__).resolve().parent))
import build_evidence as evidence  # noqa: E402
import ps4_module as pm  # noqa: E402

LIBRARY = 'libSceNpToolkit2'
UNLOCK, UNLOCK_CTOR = 'QJWQZHC0y4Q', 'uS05QSvf+tY'
REGISTER, REGISTER_CTOR = 'buMmdpEwRuM', 'wkgY4lDEV9k'
# mov rax, [r13]; mov [rbp-0x30], rax: the stack guard slot that ends the request slots.
GUARD_STORE = bytes.fromhex('488945d0')
failures = 0


def check(ok, text):
    global failures
    print(f'  [{"ok  " if ok else "fail"}] {text}')
    failures += 0 if ok else 1
    return ok


def runtime_constants():
    text = (ROOT / 'src' / 'runtime_np_toolkit2.c').read_text()
    values = {}
    for name in ('TK2_SERVICE_TROPHY', 'TK2_FUNCTION_TROPHY_REGISTER', 'TK2_FUNCTION_TROPHY_UNLOCK', 'REQUEST_BASE_SIZE',
                 'REQUEST_USER', 'UNLOCK_REQUEST_SIZE', 'UNLOCK_TROPHY_ID'):
        values[name] = int(re.search(rf'#define {name} (0x[0-9a-fA-F]+|\d+)', text).group(1), 0)
    return values


class Plugin:
    def __init__(self, path):
        module = pm.read_module(Path(path))
        loads = [p for p in module['ph'] if p['type'] == 1]
        self.image = bytearray(max(p['vaddr'] + p['memsz'] for p in loads))
        for p in loads:
            self.image[p['vaddr']:p['vaddr'] + p['filesz']] = module['elf'][p['offset']:p['offset'] + p['filesz']]
        self.text = [(p['vaddr'], p['vaddr'] + p['filesz']) for p in loads if p['flags'] & 1]
        symbols = module['symbols']
        self.slots = {}
        for target, _type, index, _addend in module['relocs']:
            if index and index < len(symbols) and symbols[index]['section'] == 0 and symbols[index]['identity']:
                name, library, _module = symbols[index]['identity']
                self.slots[target] = f'{name}#{library[0]}'

    def stub(self, address):
        code = bytes(self.image[address:address + 6])
        if code[:2] == b'\xff\x25':
            slot = address + 6 + struct.unpack('<i', code[2:])[0]
            return self.slots.get(slot)
        return None

    def calls(self, nid):
        found = []
        for low, high in self.text:
            data = bytes(self.image[low:high])
            for match in re.finditer(b'\xe8', data):
                at = match.start()
                if at + 5 > len(data):
                    continue
                target = low + at + 5 + struct.unpack_from('<i', data, at + 1)[0]
                if 0 <= target < len(self.image) and self.stub(target) == f'{nid}#{LIBRARY}':
                    found.append(low + at)
        return found

    def bytes_at(self, address, size):
        return bytes(self.image[address:address + size])


def disp(byte):
    return byte - 256 if byte > 127 else byte


def check_plugin(label, path, constants):
    plugin = Plugin(path)
    copy_fields = bytes.fromhex('8b470c85c0780389460' + '88b470889460c0fb64710884610c3')
    for name, call_nid, ctor_nid, size, function in (
            ('unlock', UNLOCK, UNLOCK_CTOR, constants['UNLOCK_REQUEST_SIZE'], constants['TK2_FUNCTION_TROPHY_UNLOCK']),
            ('register', REGISTER, REGISTER_CTOR, constants['REQUEST_BASE_SIZE'], constants['TK2_FUNCTION_TROPHY_REGISTER'])):
        sites, ctors = plugin.calls(call_nid), plugin.calls(ctor_nid)
        if not check(len(sites) == 1 and len(ctors) == 1, f'{label}: one {name} call and one request constructor call'):
            continue
        site = sites[0]
        before = plugin.bytes_at(site - 0x60, 0x60)
        # lea r12, [rbp+disp8]: the request slot; the guard store after it ends the slot.
        lea = [m.start() for m in re.finditer(b'\x4c\x8d\x65', before)]
        window = plugin.bytes_at(site - 0x80, 0x80)
        guard = window.rfind(GUARD_STORE)
        guard_disp = disp(window[guard + 3]) if guard >= 0 else None
        if not check(len(lea) == 1 and guard_disp is not None, f'{label}: the {name} request is a stack slot'):
            continue
        slot = disp(before[lea[0] + 3])
        check(guard_disp - slot == size, f'{label}: the {name} request slot is 0x{size:x} bytes (slot {slot}, guard {guard_disp})')
        # call fn(params, request): the plugin copies the caller's user into +8 of the request.
        call_sites = [m.start() for m in re.finditer(b'\xe8', before)]
        copy_targets = [site - 0x60 + at + 5 + struct.unpack_from('<i', before, at + 1)[0] for at in call_sites if at + 5 <= len(before)]
        check(any(plugin.bytes_at(t, len(copy_fields)) == copy_fields for t in copy_targets),
              f'{label}: the caller fields are copied into the {name} request (user at +{constants["REQUEST_USER"]:#x})')
        check(function in (97, 98), f'{label}: the runtime function type for {name} is a trophy function')
        if name == 'unlock':
            tail = plugin.bytes_at(site - 13, 13)
            store = disp(tail[-1]) if tail[-3:-1] == bytes.fromhex('8945') else None
            check(tail[:4] == bytes.fromhex('418b4718') and store is not None and store - slot == constants['UNLOCK_TROPHY_ID'],
                  f'{label}: the trophy id (caller +0x18) is stored at +{constants["UNLOCK_TROPHY_ID"]:#x} of the request')


def decode_default(meta, blob, offset):
    first = meta.data[blob + offset]
    if first < 0x80:
        return first >> 1
    if first < 0xC0:
        return (((first & 0x3F) << 8) | meta.data[blob + offset + 1]) >> 1
    raise ValueError('wide enum default')


def enum_value(index, type_name, field):
    meta = index.meta
    defaults = {r[0]: r for r in meta.records('fieldDefaultValues', '<3i')}
    blob = meta.section['fieldAndParameterDefaultValueData'][0]
    for type_index in index.type_indices(type_name, 'Unity.PS4.NpToolkit2.Runtime.dll'):
        t = index.types[type_index]
        for k in range(t[18]):
            if meta.string(index.fields[t[8] + k][0]) == field:
                record = defaults.get(t[8] + k)
                return decode_default(meta, blob, record[2]) if record and record[2] >= 0 else None
    return None


def check_image(label, version, constants):
    import il2cpp_index  # noqa: E402
    index = il2cpp_index.open_reported(version, 'the NpToolkit2 trophy function and service types')
    if index is None:
        return
    check(enum_value(index, 'Sony.NP.ServiceTypes', 'Trophy') == constants['TK2_SERVICE_TROPHY'], f'{label}: ServiceTypes.Trophy is the runtime service type')
    check(enum_value(index, 'Sony.NP.FunctionTypes', 'TrophyRegisterTrophyPack') == constants['TK2_FUNCTION_TROPHY_REGISTER'],
          f'{label}: FunctionTypes.TrophyRegisterTrophyPack is the runtime function type')
    check(enum_value(index, 'Sony.NP.FunctionTypes', 'TrophyUnlock') == constants['TK2_FUNCTION_TROPHY_UNLOCK'],
          f'{label}: FunctionTypes.TrophyUnlock is the runtime function type')
    address = index.method_address('PS4Controller', 'UnlockTrophy')
    low, high = index.method_bounds(address)
    code = bytes(index.boot.read(low, high - low))
    request = bytes([0xBE, constants['TK2_SERVICE_TROPHY'], 0, 0, 0, 0xBA, constants['TK2_FUNCTION_TROPHY_UNLOCK'], 0, 0, 0])
    check(request in code, f'{label}: PS4Controller.UnlockTrophy builds the request with the trophy service and unlock function')
    check(bytes.fromhex('45897728') in code,
          f'{label}: PS4Controller.UnlockTrophy stores the trophy id at +0x28 of the request (+0x18 of the plugin parameters)')


def main():
    constants = runtime_constants()
    for version in evidence.versions():
        label = evidence.key_of(version)
        evidence.report_content(version, 'its UnityNpToolkit2.prx')
        path = evidence.game_file(version, 'Media/Plugins/UnityNpToolkit2.prx')
        if path:
            check_plugin(label, path, constants)
        check_image(label, version, constants)
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
