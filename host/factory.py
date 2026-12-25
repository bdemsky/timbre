# SPDX-License-Identifier: Apache-2.0
"""Build-time USER defaults. No device or persistent storage access."""
import hashlib
import struct
import zlib

from .control_files import load, local, validate_body, write_backup
from .flash import validate
from .omel import GENRES, GLOBALS, LABEL, LISTEN, SLOTS, pack_personal, validate_listening
from .profiles import ROOT, describe, pack


def encode(doc):
    """Encode one validated backup in the firmware's startup format."""
    data = bytearray(480)
    prefs = doc['settings']
    index = prefs.get('filter', 0)
    if type(index) is not int or not 0 <= index <= 4:
        raise ValueError('Invalid converter filter')
    data[479] = index
    struct.pack_into('<4sIBB', data, 0, b'OMS3' if index else b'OMS2', 1,
                     SLOTS.index(doc['selected_slot']) + 1, prefs['brightness'])
    data[332:344] = bytes([1] + [prefs[k] for k in GLOBALS + ('class_ab', 'dre')])
    for i, key in enumerate(SLOTS):
        slot = doc['user_slots'][key]
        # Start a new revision epoch. Never seed a saturated revision counter.
        struct.pack_into('<I102s', data, 12 + 106*i, 1, pack(slot['profile']))
        tuning = b''.join(pack_personal(b) for b in slot.get('personal', [[0, 0, 0]]*6))
        struct.pack_into('8s6s7s24s', data, 344 + 45*i, slot['name'].encode('ascii'),
                         validate_listening(i+1, slot['listening']),
                         bytes(slot.get('renderer', [0]*7)), tuning)
    if len(data) != 480:
        raise ValueError('Unexpected settings layout')
    return bytes(data) + struct.pack('<I4s', zlib.crc32(data), b'DONE')


LEGACY = b'OMEL-PROFILES-01'
SECOND = b'OMEL-PROFILES-02'
MARKER = b'OMEL-PROFILES-03'  # Accepts the settings of OMS4
MARKERS = (LEGACY, SECOND, MARKER)
SIZE = 488
RANGE = (15, 121, 227)  # Level correction after a change of output range


def sealed(record):
    record = bytearray(record)
    struct.pack_into('<I4s', record, 480, zlib.crc32(record[:480]), b'DONE')
    return bytes(record)


def extras(record):
    """Settings a JSON backup does not carry. Same limits as src/settings.c."""
    flags, gain, strengths = record[10], record[11], int.from_bytes(record[330:332], 'little')
    steps = [strengths >> 3*i & 7 for i in range(3)]
    if (flags & 128 or gain > 16 or strengths >> 9 or max(steps) > 5
            or (flags >> 4 and record[340])):
        raise ValueError('Invalid saved settings')
    return dict(high_range=bool(flags & 1), spdif=bool(flags & 2), microphone=not flags & 4,
                usb_class=1 if flags & 8 else 2, genre=GENRES[(flags >> 4)-1] if flags >> 4 else None,
                mic_attenuation=gain, strengths=[20*n for n in steps])


def base_record(record):
    """The same settings without the additions of OMS4."""
    extras(record)
    out = bytearray(record)
    out[10:12] = out[330:332] = b'\0\0'
    if out[3] == ord('4'):
        for i in RANGE:
            out[i] = 0
    more = out != bytearray(record)
    if out[:4] != (b'OMS4' if more else b'OMS3' if out[479] else b'OMS2'):
        raise ValueError('Unsupported settings version')
    out[3] = ord('3' if out[479] else '2')
    return sealed(out)


def envelope(doc, marker=MARKER):
    record = encode(doc)
    if marker == LEGACY and record[479]:
        raise ValueError('Nondefault filter requires a newer Timbre template')
    return marker + record + bytes(x ^ 255 for x in record)


def locate(image):
    """Find only our explicit linked settings object, never arbitrary padding."""
    offset = max(image.find(m) for m in MARKERS)
    if offset < 4100 or sum(image.count(m) for m in MARKERS) != 1:
        raise ValueError('Expected exactly one personal build marker after recovery')
    start = offset + len(MARKER)
    record = image[start:start+SIZE]
    inverse = image[start+SIZE:start+2*SIZE]
    if (len(inverse) != SIZE or record[479] > 4 or record[484:] != b'DONE'
            or (image.startswith(LEGACY, offset) and record[479])
            or (record[3] == ord('4') and not image.startswith(MARKER, offset))
            or record[480:484] != struct.pack('<I', zlib.crc32(record[:480]))
            or any((a ^ b) != 255 for a, b in zip(record, inverse))):
        raise ValueError('Invalid or damaged startup record')
    base_record(record)
    return offset


def startup_backup(image):
    """Decode only the paired startup object. Never infer live settings."""
    offset = locate(image)
    start = offset + len(MARKER)
    return _record_backup(image[start:start+SIZE])


def _record_backup(record, *, journal=False):
    record = base_record(record)
    if record[8] not in (1, 2, 3):
        raise ValueError('Invalid startup slot')
    prefs = dict(zip(GLOBALS + ('class_ab', 'dre'), record[333:344]))
    prefs.update(brightness=record[9], filter=record[479])
    slots = {}
    for i, key in enumerate(SLOTS):
        pos = 12 + 106*i
        rev, profile = struct.unpack_from('<I102s', record, pos)
        name, listening, renderer, tuning = struct.unpack_from('8s6s7s24s', record, 344+45*i)
        slot = dict(name=name.rstrip(b'\0').decode('ascii'), revision=rev,
                    profile=describe(profile if profile[6] else profile[:68]), listening=dict(zip(LISTEN, listening)))
        if any(renderer):
            slot['renderer'] = list(renderer)
        if any(tuning):
            slot['personal'] = [list(b) for b in struct.iter_unpack('<HBb', tuning)]
        slots[key] = slot
    body = dict(device=LABEL, selected_slot=SLOTS[record[8]-1], settings=prefs, user_slots=slots)
    validate_body(dict(body, version=3, time=''))
    canonical = bytearray(encode(body))
    if journal:
        # Only the generation and per-slot revisions differ from a
        # personalized image. Rebuild the seal over the original counters.
        canonical[4:8] = record[4:8]
        for pos in (12,118,224):
            if not any(record[pos:pos+4]) and any(record[pos+4:pos+106]):
                raise ValueError('Unversioned slot contains profile data')
            canonical[pos:pos+4] = record[pos:pos+4]
        struct.pack_into('<I', canonical, 480, zlib.crc32(canonical[:480]))
    if canonical != record:
        raise ValueError('Noncanonical startup settings')
    return body


def journal_backup(image, *, previous=False):
    """Read only the two layout-v1 sectors, independent of program integrity."""
    if len(image) == 0x40000:
        image = image[0x36000:0x38000]
    if len(image) != 8192:
        raise ValueError('Expected two 4 KiB banks or one complete 256 KiB snapshot')
    valid, status = [], {}
    for i, name in enumerate(('A', 'B')):
        sector = image[i*4096:(i+1)*4096]
        record = sector[:SIZE]
        if sector[SIZE:] != b'\xff'*(4096-SIZE):
            raise ValueError(f'Unknown data after bank {name} record')
        if record == b'\xff'*SIZE:
            status[name] = 'empty'
        elif record[484:] != b'DONE' or zlib.crc32(record[:480]) != int.from_bytes(record[480:484],'little'):
            status[name] = 'unconfirmed'
        else:
            generation = int.from_bytes(record[4:8], 'little')
            if not generation or record[332] != 1:
                raise ValueError(f'Unsupported saved record in bank {name}')
            valid.append((generation, name, _record_backup(record, journal=True), extras(record)))
            status[name] = 'valid'
    if not valid:
        raise ValueError('No confirmed saved profiles in either bank')
    if len(valid) == 2 and valid[0][0] == valid[1][0]:
        raise ValueError('Ambiguous saved generations')
    if previous and len(valid) != 2:
        raise ValueError('Previous save requires two confirmed generations')
    order = sorted(valid, key=lambda v: v[0])
    generation, bank, body, more = order[0 if previous else -1]
    return body, dict(generation=generation, bank=bank, banks=status, not_in_backup=more)


def extract(args):
    path = local(args.image)
    journal = args.journal
    if args.previous and not journal:
        raise ValueError('Use --previous with --journal only')
    if path.stat().st_size > (0x40000 if journal else 0x36000):
        raise ValueError('Expected a 256 KiB snapshot or bank pair' if journal else 'Expected a Timbre program only')
    image = path.read_bytes()
    digest = hashlib.sha256(image).hexdigest()
    # Read-only extraction does not grant installer trust to the source.
    if journal:
        if args.sha256 is not None and args.sha256 != digest:
            raise ValueError('Snapshot digest mismatch')
        body, metadata = journal_backup(image, previous=args.previous)
    else:
        validate(image, 'open', digest if args.sha256 is None else args.sha256)
        body, metadata = startup_backup(image), {}
    doc = write_backup(body, args.output)
    return dict(offline=True, applied=False, source_sha256=digest,
                selected_slot=doc['selected_slot'], backup_sha256=doc['sha256'], **metadata)


SERIAL = b'TIMBRE-SERIAL-01'


def serial_record(value):
    if value is not None and (not 1 <= len(value) <= 16 or any(not 33 <= ord(c) <= 126 for c in value)):
        raise ValueError('Serial must be 1–16 printable ASCII characters without spaces')
    raw = (value or '').encode('ascii').ljust(16, b'\0')
    return raw + bytes(c ^ 255 for c in raw)


def serial_location(image):
    offset = image.find(SERIAL)
    profiles = locate(image)
    if (offset < 4100 or image.count(SERIAL) != 1 or offset+48 > len(image)
            or not (offset+48 <= profiles or offset >= profiles+len(MARKER)+2*SIZE)):
        raise ValueError('Expected a unique USB serial record outside recovery and profiles')
    start = offset + len(SERIAL)
    old = image[start:start+32]
    name = old[:16].rstrip(b'\0').decode('latin1') or None
    if old != serial_record(name):
        raise ValueError('Damaged USB serial record')
    return start, name


def with_serial(image, expected, value):
    validate(image, 'open', expected)
    start, _ = serial_location(image)
    result = image[:start] + serial_record(value) + image[start+32:]
    if result[start:start+32] != serial_record(value):
        raise ValueError('USB serial verification failed')
    report = validate(result, 'open', hashlib.sha256(result).hexdigest())
    report.update(usb_serial=value, action='prepared', applied=False)
    return result, report


def serial_command(args):
    from . import device
    from .flash import local_pin
    if args.value is None and not args.clear:
        if args.output or args.profiles or args.dry_run or args.yes:
            raise ValueError('Specify a USB serial or --clear to prepare a program')
        with device.session() as client:
            current = client.settings()
        if 'usb_serial' not in current:
            raise ValueError('This firmware does not report a USB serial')
        return {'usb_serial':current['usb_serial']}
    serial_record(args.value)
    if args.dry_run and args.output:
        raise ValueError('Choose --dry-run or --output')
    if not args.output and not args.dry_run:
        raise ValueError('Use --output FILE or --dry-run. Include --profiles BACKUP to keep settings.')
    pin = local_pin()
    image = local(ROOT/'release/Timbre.bin').read_bytes()
    if args.profiles:
        image, personal = personalize_from_file(image, pin, args.profiles)
        pin = personal['sha256']
    result, report = with_serial(image, pin, args.value)
    report.update(startup_profiles=args.profiles or 'default', offline=True)
    if args.output:
        with local(args.output).open('xb') as f:
            f.write(result)
        report.update(output=args.output)
    else:
        report.update(action='preview')
    return report


def personalize(image, expected, doc):
    validate(image, 'open', expected)
    offset = locate(image)
    payload = envelope(doc, image[offset:offset+len(MARKER)])
    result = image[:offset] + payload + image[offset+len(payload):]
    check_image(doc, result)
    digest = hashlib.sha256(result).hexdigest()
    report = validate(result, 'open', digest)
    report.update(action='prepared', template_sha256=expected.lower(),
                  selected_slot=doc['selected_slot'], settings_offset=offset+len(MARKER),
                  changed_sectors=sorted({i//4096 for i,(a,b) in enumerate(zip(image,result)) if a!=b}))
    return result, report


def personalize_from_file(image, expected, filename):
    """Only decoded settings cross from a prior program into a trusted template."""
    if not str(filename).lower().endswith('.bin'):
        return personalize(image, expected, load(filename))
    from .flash import PROGRAM_LIMIT
    source = local(filename)
    if not source.is_file() or not 4100 <= source.stat().st_size <= PROGRAM_LIMIT:
        raise ValueError('Expected a personal Timbre program')
    with source.open('rb') as stream:
        previous = stream.read(PROGRAM_LIMIT+1)
    # As with extract, the digest records provenance, not publisher trust.
    prior = hashlib.sha256(previous).hexdigest()
    validate(previous, 'open', prior)
    output, report = personalize(image, expected, startup_backup(previous))
    report.update(startup_source_sha256=prior)
    return output, report


def prepare(args):
    image = local(args.image)
    if image.stat().st_size > 0x36000:
        raise ValueError('Expected only a program image')
    from .flash import local_pin
    expected = args.sha256 if args.sha256 is not None else local_pin()
    output, report = personalize_from_file(image.read_bytes(), expected, args.backup)
    with local(args.output).open('xb') as dest:
        dest.write(output)
    return report


def check_image(doc, image):
    offset = locate(image)
    if not image.startswith(envelope(doc, image[offset:offset+len(MARKER)]), offset):
        raise ValueError('Expected exactly one matching startup record in the linked image')
