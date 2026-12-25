# SPDX-License-Identifier: Apache-2.0
"""Small, read-only OMEL snapshots for CLI metering and profile comparison."""
from itertools import combinations

from . import open_hardware
from .omel import genre_name, FILTERS, MODES, SLOTS, converter_report
from .open_hardware import number


def _page(client, n, optional=False):
    try:
        data = client.ask(24, page=n)[26:60]
    except ValueError as exc:
        if optional and str(exc) == 'range':
            return None
        raise
    if len(data) != 34 or data[0] not in ((1, 2) if n == 102 else (1,)) or data[1] != n:
        raise ValueError(f'Invalid telemetry page {n}')
    return data


def read_capture(client, epoch):
    """Aggregate statistics only, sampled independently of the permission report."""
    import struct
    raw = _page(client, 103, optional=True)
    if raw is None:
        return None
    phases = ('waiting', 'loading', 'configuring', 'enabling', 'capturing', 'held')
    faults = ('none', 'admission', 'table', 'codec', 'enable', 'transfer',
              'DMA deadline', 'clock correction', 'EP1 submit', 'host retirement',
              'EP1 quarantined')
    phase, fault = raw[2:4]
    tag, packets, late, corrections, delta, peak, poll, ticks = struct.unpack_from('<IIIIiIIH', raw, 4)
    if (phase >= len(phases) or fault >= len(faults) or (phase == 5) != bool(fault)
            or not 1 <= ticks <= 1000 or abs(delta) > 146100):
        raise ValueError('Invalid microphone diagnostics')
    if tag != epoch:
        return None
    return dict(phase=phases[phase], fault=faults[fault], packets=packets, late=late,
                corrections=corrections, last_delta=delta, peak_cycles=peak,
                peak_us=round(peak/ticks, 3), max_poll_us=poll)


def read_buttons(client):
    """Last scanner observation. Recognition does not imply host delivery."""
    raw = _page(client, 99, optional=True)
    if raw is None:
        return None
    flags, contacts, action, slot = raw[2:6]
    actions = {0: None, 1: 'volume up', 2: 'volume down', 4: 'next track',
               8: 'previous track', 16: 'next slot', 32: 'dry', 64: 'cycle spatial', 128: 'play or pause'}
    if (flags & 128 or (flags & 32 and not flags & 8) or contacts > 5 or
            action not in actions or slot > 3 or bool(action) != bool(slot)):
        raise ValueError('Invalid button snapshot')
    return dict(ready=bool(flags & 1), armed=bool(flags & 2), local=bool(flags & 4),
                inflight=bool(flags & 8), neutral=bool(flags & 16), late=bool(flags & 32),
                extended=bool(flags & 64), contacts=('unknown', 'released', 'up', 'down',
                'both', 'invalid')[contacts], gesture=actions[action], slot=slot or None,
                gestures=number(raw,6), last_ms=number(raw,10), scans=number(raw,14),
                invalid=number(raw,18), ticket=number(raw,22), lost_keys=number(raw,26),
                generation=number(raw,30))


def read_gpio(client):
    """Cached button scan, with no inferred jack or load identity."""
    raw = _page(client, 101, optional=True)
    if raw is None:
        return None
    low, high, stable, scans, ms, generation = (number(raw, i) for i in range(2, 26, 4))
    if (not stable or not (low or high) or 0xffffffff in (low, high) or any(raw[26:])):
        raise ValueError('Invalid GPIO snapshot')
    return dict(low=low, high=high, stable_scans=stable, scans=scans,
                sample_ms=ms, generation=generation)


def read_accessory(client):
    """Read the cached conversion at boot. No live sensing or plug inference."""
    raw = _page(client, 97, optional=True)
    if raw is None:
        return None
    valid, detected = raw[2:4]
    value, polls = number(raw, 4), number(raw, 8)
    if (valid > 1 or detected != (valid and 6 <= value <= 899) or
            not 1 <= polls <= 256 or (not valid and (value or polls != 256)) or any(raw[12:])):
        raise ValueError('Invalid accessory snapshot')
    return dict(adc2=value if valid else None, headset_candidate=bool(detected) if valid else None,
                polls=polls, timeout=not valid)


def read_stack(client):
    """Explicit request only. Firmware rechecks idle before scanning its stack."""
    if client.diag(1)['state'] != 1:
        raise ValueError('Stack query requires idle firmware. Stop streaming first.')
    try:
        raw = _page(client, 96)
    except ValueError as exc:
        if str(exc) in ('range', 'unknown operation'):
            raise ValueError('Stack watermark unavailable on this firmware') from exc
        if str(exc) == 'busy':
            raise ValueError('Stack query requires idle firmware. Stop streaming first.') from exc
        raise
    ok, reserved, used, untouched, guard = (number(raw,i) for i in range(2,22,4))
    if ok != 1:
        raise ValueError('Stack guard failed or missing')
    if (reserved != 3840 or guard != 16 or used + untouched + guard != reserved
            or any(raw[22:])):
        raise ValueError('Invalid stack watermark layout')
    return dict(guard_ok=True, reserved_bytes=reserved, used_bytes=used,
                untouched_bytes=untouched, guard_bytes=guard)


def converter_status(prefs, report, active):
    """Compare one preference snapshot with the last startup readbacks."""
    result = {}
    for key, request, supported, matched in (
            ('filter', FILTERS[prefs[34]] if 'filter' in report else None,
             prefs[32] & 32, prefs[33] & 32),
            ('supply', ('adaptive', 'fixed')[prefs[30]], prefs[32] & 8, prefs[33] & 8),
            ('gain', ('low', 'high')[prefs[36]] if prefs[35] else None,
             prefs[35], prefs[37] == prefs[36]+1)):
        state = ('unavailable' if request is None else 'preference only' if not supported
                 else 'applied' if matched else 'pending' if active[key] is not None
                 else 'awaiting readback')
        result[key] = dict(requested=request, active=active[key], state=state)
    sent = report.get('commanded_dre')
    state = ('preference only' if not prefs[32] & 16 else 'awaiting command' if sent is None
             else 'commanded' if sent == prefs[31] else 'pending')
    result['dre'] = dict(requested=bool(prefs[31]), active=None, state=state,
                         commanded=None if sent is None else bool(sent))
    return result


def read_controls(client):
    """Follow button changes without reading the three complete profile banks."""
    if not client.caps & 16:
        raise ValueError('Live controls require profile readback')
    for _ in range(2):
        rev = client.diag(1)['revision']
        slot = client.ask(13, 1, rev)[26]
        if not 1 <= slot <= len(SLOTS):
            raise ValueError('Invalid selected profile')
        bank = rev if slot == 1 else client.diag(slot)['revision']
        listening = client.listening(slot, bank)
        renderer = client.renderer(slot, rev=bank)
        page = client.ask(16, 1, rev)
        bypass = page[33]
        genre = genre_name(page)
        prefs = client.ask(13, 1, rev)
        if slot != prefs[26]:
            continue
        if prefs[27] > 254 or prefs[28] > 1 or bypass > 1:
            raise ValueError('Invalid live controls')
        report = converter_report(prefs)
        active = report.get('active_range', 0)
        converter = dict(
            gain=('low', 'high')[active-1] if active else None,
            filter=FILTERS[report['active_filter']] if 'active_filter' in report else None,
            supply=('adaptive', 'fixed')[report['active_class_ab']] if 'active_class_ab' in report else None)
        return dict(**({'genre':genre} if genre else {}), selected_slot=SLOTS[slot-1], selected_revision=bank, active_converter=converter,
                    converter_status=converter_status(prefs, report, converter),
                    host_loss_db=prefs[27]/2, host_muted=bool(prefs[28]), bypass=bool(bypass),
                    listening=MODES[listening['mode']], renderer=renderer['selected'],
                    rendering=renderer['rendering'], status=renderer['status'])
    raise ValueError('Selection changed twice during readback. Retry when stable.')


def endpoint_delta(previous, current):
    """Differences between successive samples of one EP7 generation."""
    if (not previous or not current or not current.get('generation') or
            previous.get('generation') != current['generation']):
        return None
    a, b = previous.get('ep7'), current.get('ep7')
    if not a or not b or not b.get('dma_rate') or a.get('dma_rate') != b['dma_rate']:
        return None
    diff = {}
    for name in ('packets', 'overrun_flags', 'data_error_flags', 'gaps_200us'):
        if not isinstance(a.get(name), int) or not isinstance(b.get(name), int) or b[name] < a[name]:
            return None
        diff[name] = b[name] - a[name]
    return diff


def read_meters(client, *, trace_overrun=False):
    """Read instrumented counters without polling the full hardware trace."""
    if not client.caps & 16:
        return client.diag(1)
    result = client.meters()
    result['workload'] = None
    result['timing_source'] = None
    active = result['active_slot']
    if active and result['running'] and not result['pending']:
        if active not in (1, 2, 3):
            raise ValueError('Invalid active profile')
        renderer = client.renderer(active, rev=result['active_revision'])
        result['renderer'] = renderer
        result['limiter'] = dict(attacks=renderer['limiter_attacks'])
    raw = _page(client, 86, optional=True)
    if raw is None:
        return result
    generation, scale = number(raw, 2), number(raw, 14)
    # The stream generation and health's DMA ownership generation are distinct.
    packet = dict(generation=generation,
                  max_gap_us=number(raw, 6)/scale if scale else None,
                  max_pre_publish_us=number(raw, 10)/scale if scale else None,
                  ahead_blocks=number(raw, 18), queued_frames=number(raw, 22),
                  max_out_gap_us=number(raw, 26))
    packet['dsd'] = open_hardware.decode_dsd(_page(client,102,optional=True),generation)
    result['packet_timing'] = packet
    flags = _page(client, 88, optional=True)
    if flags is None:
        return result
    if flags[15] & ~15:
        raise ValueError('Unknown timing capabilities')
    if flags[15] & 2:
        rx = _page(client, 92)
        if number(rx, 2) != generation:
            raise ValueError('USB stream changed during endpoint sampling')
        packet['ep7'] = dict(zip(('packets', 'bytes', 'overrun_flags', 'data_error_flags',
                                  'gaps_200us', 'csr_or', 'dma_rate'),
                                 (number(rx, i) for i in range(6, 34, 4))))
        if result.get('underruns'):
            detail = _page(client,100,optional=True)
            if detail is not None:
                first = open_hardware.decode_shortage(detail,generation)
                packet['first_shortage'] = first
                if first['later_pcm_observed']:
                    packet['shortage_context'] = 'pcm_resumed'
                elif (not result['running'] and result.get('alternate') == 0
                      and first['packet'] and first['packet'] == first['packets_now']
                      and first['packet'] == packet['ep7']['packets']):
                    packet['shortage_context'] = 'after_last_packet'
                else:
                    packet['shortage_context'] = 'undetermined'
        if trace_overrun and packet['ep7']['overrun_flags']:
            first = _page(client, 95, optional=True)
            packet['ep7']['first'] = (open_hardware.decode_first_overrun(first, generation)
                                      if first is not None else None)
    if flags[15] & 4:
        history = _page(client, 98, optional=True)
        if history is not None:
            packet['passes'] = open_hardware.decode_passes(
                history, generation, scale, uac=getattr(client, 'uac', None))
    cpu, workload = open_hardware.timing_pages(lambda n: _page(client, n), flags[15])
    if cpu is not None:
        result['load'] = open_hardware.decode_cpu(cpu, generation, scale, uac=getattr(client, 'uac', None))
    if workload is not None:
        result['workload'] = open_hardware.decode_workload(workload, generation, cpu)
    if result['load'] or result['workload']:
        rate = packet.get('ep7', {}).get('dma_rate')
        result['timing_source'] = ('previous_stream' if not result['running'] else
                                   'rate_transition' if rate and rate != result.get('rate') else
                                   'latest_complete_window')
    return result


def _preferences(slot):
    """Exclude live counters, labels and revisions from listening comparisons."""
    profile = slot['profile']
    fields = {key: value for key, value in profile.items() if key != 'bands'}
    for n, band in enumerate(profile['bands'], 1):
        fields[f'band_{n}'] = band
    for key, value in slot['listening'].items():
        fields['listening.' + key] = value
    for key in ('selected', 'strength', 'trim_tenths', 'direct', 'early', 'late'):
        fields['renderer.' + key] = slot['renderer'][key]
    fields['personal'] = slot['personal']
    return fields


def compare(client):
    """Read each bank by address. Stored preferences can differ while bypassed."""
    if not client.caps & 16:
        raise ValueError('Comparison requires profile and listening readback')
    settings = client.settings()
    if not 1 <= settings['selected'] <= len(SLOTS):
        raise ValueError('Invalid selected slot')
    banks = client.profiles()
    for i, name in enumerate(SLOTS, 1):
        bank = banks[name]
        bank['personal'] = client.personal(i, rev=bank['revision'])
    differences = {}
    for left, right in combinations(SLOTS, 2):
        a, b = _preferences(banks[left]), _preferences(banks[right])
        differences[f'{left}/{right}'] = {
            key: {left: a.get(key), right: b.get(key)}
            for key in sorted(a.keys() | b.keys()) if a.get(key) != b.get(key)}
    return dict(settings=settings, banks=banks, live=read_meters(client),
                preference_differences=differences)


def read_saved_settings(client):
    """Raw state of the settings banks. Pages 104 and 105, else None."""
    import struct
    a = _page(client, 104, optional=True)
    if a is None:
        return None
    b = _page(client, 105)
    if (a[:2] != bytes((1, 104)) or b[:2] != bytes((1, 105)) or not 1 <= a[2] <= 3 or a[3] > 4 or
            a[4] > 3 or a[5] > 15 or any(a[28:])):
        raise ValueError('Invalid saved settings report')
    raw = struct.unpack_from('<8I', b, 2)
    cycles = struct.unpack_from('<3I', a, 12)
    return dict(stage=('read only', 'one save per start', 'automatic')[a[2]-1],
                load=('ok', 'empty', 'invalid', 'read error', 'stale')[a[3]],
                damaged_banks=[n for i, n in enumerate('AB') if a[4] >> i & 1],
                **{k: bool(a[5] >> i & 1) for i, k in enumerate(('known', 'skipped', 'failed', 'saved'))},
                fault_restarts=a[6], store_phase=a[7], rom_calls=struct.unpack_from('<I', a, 8)[0],
                longest_cycles=dict(zip(('read', 'erase', 'program'), cycles)),
                generation=struct.unpack_from('<I', a, 24)[0],
                # Begin, operation, End. The last End does not fit in the page.
                raw_results=dict(read=raw[:3], erase=raw[3:6], program=raw[6:8]))
