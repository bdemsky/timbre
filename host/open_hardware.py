# SPDX-License-Identifier: Apache-2.0
"""Standalone OMEL diagnostic reader for a controller-selected Timbre.

Call only after discovery. Takes exclusive session ownership. No device
enumeration, legacy probes, updater, configuration or profile writes.
"""
import secrets
import struct
import zlib


def number(data, offset):
    return struct.unpack_from('<I', data, offset)[0]


def decode(pages):
    a, b, c = pages
    if (any(len(p) != 34 for p in pages) or a[:2] != b'\1\0' or b[:2] != b'\1\1'
            or c[:2] not in (b'\1\2', b'\2\2', b'\3\2', b'\4\2')):
        raise ValueError('Unsupported hardware telemetry')
    info = dict(stage=a[2], chip=a[3], samples=a[4], alternate_trim=a[5],
                ids=[a[6:11].hex(), a[11:16].hex()], processor=number(a, 16),
                trim=[number(a, 20), number(a, 24)], command=number(a, 28), pll=a[32], fault=a[33],
                cycles=number(b, 2), ticks=number(b, 6), scale=number(b, 10), status=number(b, 14),
                position=number(b, 18), blocks=number(b, 22), elapsed_ms=number(b, 26), dma=b[30],
                disable_requested=b[31], probe_error=b[32], controls_low=b[33],
                uncertain=number(c, 2), coalesced=number(c, 6), service=number(c, 10),
                gap=number(c, 14), missed=number(c, 18))
    if c[0] == 2:
        if c[24] > 3 or c[25] > 1 or c[26] == 255 or any(c[31:]):
            raise ValueError('Invalid bench status')
        info.update(pair_phase=c[22], pair_fault=c[23],
                    shutdown=('none', 'running', 'complete', 'incomplete')[c[24]],
                    released=bool(c[25]), effective_db=-c[26]/2, high_pads=number(c, 27))
    elif c[0] in (3, 4):
        if c[0] == 4:
            if c[33] or any(c[24:32]) or info['scale'] != 360:
                raise ValueError('Invalid cycle trace')
            info.update(timebase='mcycle', assumed_mhz=360)
        if c[23] > 1 or c[32] > 1 or c[33] > 2:
            raise ValueError('Invalid startup trace')
        info.update(hid_trace=True, first_power=c[22], setup_seen=bool(c[23]),
                    first_cycles=number(c, 24), first_ticks=number(c, 28),
                    window=bool(c[32]), timer_passes=c[33])
    elif any(c[22:]):
        raise ValueError('Unexpected extension')
    return info


def read_hardware(exchange, *, uac=2, sample_mtime=False, publication=False, clocks=False, timing=False, tree=False, xti=False, edges=False, audition=False, follow=False, cadence=False, gates=False, start_domains=False, history=False, extra=False):
    """exchange accepts and returns one 64-byte report including ID 7."""
    token = secrets.token_bytes(8)
    if not any(token):
        raise ValueError('Empty token')

    sequence = 0
    def ask(op, page=0):
        nonlocal sequence
        body = b'OMEL\0\0\1' + bytes([op]) + token
        if op == 24:
            sequence += 1
            body += struct.pack('<BBBIBB', sequence, 1, page, 0, uac, 0)
        body = body.ljust(59, b'\0')
        q = b'\7' + body + struct.pack('<I', zlib.crc32(body))
        a = exchange(q)
        if (not a or len(a) != 64 or a[:8] != q[:8] or a[8] != op+128 or a[9:17] != token
                or number(a, 60) != zlib.crc32(a[1:60])):
            raise ValueError('Invalid OMEL response')
        if op == 24 and (a[17:20] != q[17:20] or a[24:26] != q[24:26]):
            raise ValueError('Wrong sequence, slot, page, mode or status')
        return a

    hello = ask(1)
    if (hello[17:20] != b'\0\1\0' or (number(hello, 20) not in (8, 24, 56, 88, 120)
            and not (uac == 1 and number(hello, 20) in (152, 184)))
            or any(hello[24:60])):
        raise ValueError('Unsupported OMEL device')
    result = decode([ask(24, i)[26:60] for i in range(3)])
    if sample_mtime:
        if result.get('timebase') != 'mcycle':
            raise ValueError('Cycle trace required')
        samples = []
        for i in (3, 4):
            p = ask(24, i)[26:60]
            if p[:2] != bytes((4, i)) or p[2] > 1 or any(p[15:]):
                raise ValueError('Invalid MTIME response')
            ticks = int.from_bytes(p[7:15], 'little') if p[2] else None
            samples.append(dict(mcycle=number(p, 3), mtime=ticks))
            if not p[2]:
                break
        result['raw_samples'] = samples
    if publication:
        if 'pair_phase' not in result:
            raise ValueError('Audio build required')
        p = ask(24, 5)[26:60]
        names = ('empty', 'committed', 'gap', 'invalid_recheck', 'cursor_jump',
                 'short_lead', 'clock_before', 'late_before', 'fence', 'clock_after',
                 'late_after', 'invalid_initial', 'batch', 'stalled')
        code, old, first, second, dest, before, after, blocks = struct.unpack('<8I', p[2:])
        def available(n):
            return None if n == 0xffffffff else n
        if (p[:2] != bytes((1,5)) or code >= len(names)
                or any(n != 0xffffffff and (n >= 19200 or n % 4)
                       for n in (old, first, second, dest))
                or (dest != 0xffffffff and dest % 48)):
            raise ValueError('Invalid publication record')
        result['publication'] = dict(result=names[code], previous=available(old),
            first=available(first), second=available(second), destination=available(dest),
            before_ticks=available(before), after_ticks=available(after), blocks=blocks)
    if tree:
        if 'pair_phase' not in result:
            raise ValueError('Audio build required')
        p = ask(24, 8)[26:60]
        if p[:2] != bytes((1,8)):
            raise ValueError('Invalid clock tree schema')
        names = ('gate','reset','oscillator','domain_select','out0','out1','domain','audio_pll')
        result['clock_tree'] = dict(zip(names,struct.unpack('<8I',p[2:])))
    if timing:
        if 'pair_phase' not in result:
            raise ValueError('Audio build required')
        p = ask(24, 7)[26:60]
        if p[:2] != bytes((1,7)):
            raise ValueError('Invalid timing schema')
        def context(bits):
            if bits >> 20:
                raise ValueError('Unexpected timing flags')
            return dict(phase=bits & 255, blocks=(bits >> 8) & 255,
                        feedback=bool(bits & 65536), control=bool(bits & 131072),
                        active=bool(bits & 262144), transition=bool(bits & 524288))
        service, gap, count, peak, block, underruns, fault, last = struct.unpack('<8I',p[2:])
        result['timing'] = dict(service=context(service), preceding_gap=context(gap),
                                feedback_passes=count, feedback_peak=peak,
                                single_block_without_feedback_peak=block, underruns=underruns,
                                fault_gap_us=fault, last=context(last))
    if clocks:
        if 'pair_phase' not in result:
            raise ValueError('Audio build required')
        p = ask(24, 6)[26:60]
        if p[:2] != bytes((1,6)):
            raise ValueError('Invalid clock probe schema')
        names = ('source','power','predivide','output_div','fraction_low','fraction_mid',
                 'fraction_high','integer','mode','calibration','mask','start','stale_status',
                 'last_status','combined_status','polls')
        result['clock_probe'] = {addr:dict(zip(names,p[i:i+16]))
                                 for addr,i in [('0x31',2),('0x33',18)]}
    if audition:
        p = ask(24,39)[26:60]
        if (p[:2]!=bytes((1,39)) or p[2] not in (1,2) or p[3]>1 or p[4]>3 or p[11]>1 or any(p[12:])):
            raise ValueError('Invalid playback experiment report')
        result['audition']=dict(pll_only=p[2]==2,timeout_continued=bool(p[3]), ready_mask=p[4],
            pll_source=list(p[5:7]), after_calibration=list(p[7:9]),
            after_level=list(p[9:11]), reached_release=bool(p[11]))
    if gates:
        words=[]
        valid=None
        for page in (42,43):
            row=ask(24,page)[26:60]
            if (row[:2]!=bytes((1,page)) or row[2]>1 or row[3] or any(row[32:])
                    or (valid is not None and valid!=row[2]) or (not row[2] and any(row[4:]))):
                raise ValueError('Invalid clock domain capture')
            valid=row[2]
            words.extend(struct.unpack_from('<7I',row,4))
        names=('gate_before','reset_before','gate','reset','system_pll','trim',
               'timer_select','timer_select1','timer_control','timer_control1',
               'codec_gate','codec_power','codec_ctrl','codec_aux')
        result['gates']=dict(zip(names,words)) if valid else None
    if start_domains:
        result['start_domains'] = {}
        for page, address in ((44, '0x31'), (45, '0x33')):
            row = ask(24, page)[26:60]
            if (row[:2] != bytes((1, page)) or row[2:4] not in
                    (bytes((0, 0)), bytes((1, 0)), bytes((1, 1))) or
                    any(row[32:]) or (not row[3] and any(row[4:]))):
                raise ValueError('Invalid START domain snapshot')
            names = ('timer_select', 'timer_select1', 'codec_gate', 'codec_power',
                     'codec_ctrl', 'codec_aux', 'trim')
            result['start_domains'][address] = dict(
                attempted=bool(row[2]),
                values=dict(zip(names, struct.unpack_from('<7I', row, 4))) if row[3] else None)
    if history:
        row = ask(24, 46)[26:60]
        if row[:2] != bytes((1, 46)) or row[2] > 7 or row[3] or any(row[4+4*row[2]:]):
            raise ValueError('Invalid reset history')
        times = struct.unpack_from('<7I', row, 4)[:row[2]]
        names = ('assert', 'release', 'first_id', 'ids_done', 'repeat_done',
                 'defaults_done', 'quiet_done')
        result['reset_history_us'] = dict(zip(names, times))
        row = ask(24, 47)[26:60]
        if (row[:2] != bytes((1, 47)) or row[2] > 2 or row[3] or
                any(row[24:]) or (row[2] != 2 and any(row[4:24]))):
            raise ValueError('Invalid post-filter analog observation')
        addresses = ('0x20120088','0x2012008C','0x20120090','0x20120094','0x201200A0')
        result['analog_after_filter'] = dict(attempted=bool(row[2]),
            values=dict(zip(addresses, struct.unpack_from('<5I', row, 4))) if row[2] == 2 else None)
    if extra:
        names = ('pad8', 'pad10', 'pad21', 'pad32', 'pad33', 'pad34',
                 '0x21001000', '0x20002010', '0x20120088', '0x2012008C',
                 '0x20120090', '0x20120094', '0x2012009C', '0x201200A0')
        result['extra_start'] = {}
        mode = None
        for k, addr in enumerate(('0x31', '0x33')):
            words = []
            state = None
            for page in (48+2*k, 49+2*k):
                row = ask(24, page)[26:60]
                if (row[:2] != bytes((1, page)) or row[2] > 2 or any(row[32:])
                        or (row[2] != 2 and any(row[4:32]))
                        or (row[3] and (row[3] & 63) not in (49, 51))
                        or state not in (None, row[2]) or mode not in (None, row[3])):
                    raise ValueError('Invalid or changing START extension')
                state, mode = row[2:4]
                words.extend(struct.unpack_from('<7I', row, 4))
            result['extra_start'][addr] = dict(attempted=bool(state),
                values=dict(zip(names, words)) if state == 2 else None)
        if mode:
            result['direct_probe'] = dict(chip=hex(mode & 63), early=bool(mode & 64),
                                          requested_power=0xf2 if mode & 128 else 0xfa)
    if cadence:
        data=ask(24,41)[26:60]
        if data[:2]!=bytes((1,41)):
            raise ValueError('Unexpected clock timeline')
        result['cadence']={}
        for k,addr in enumerate(('0x31','0x33')):
            pre,direct,post,status,bits,count,reserved=struct.unpack_from('<IIIBBBB',data,2+16*k)
            if reserved or bits not in (0,1,3,7) or count>11 or (count and bits!=7):
                raise ValueError('Invalid clock timeline')
            result['cadence'][addr]=dict(before_start_us=pre if bits&1 else None,
                direct_us=direct if bits&2 else None,after_filter_us=post if bits&4 else None,
                after_filter_status=status if bits&4 else None,verified=count)
    if follow:
        p=ask(24,40)[26:60]
        if p[:2]!=bytes((1,40)) or number(p,2)!=12000:
            raise ValueError('Unexpected direct-clock experiment')
        result['follow']={}
        for k,addr in enumerate(('0x31','0x33')):
            row=p[6+14*k:20+14*k]
            gap=number(row,0)
            seen,matched=row[4:6]
            rate = row[13]
            probe = result.get('direct_probe')
            if probe and probe['chip'] == addr:
                early = probe['early']
                invalid = (rate or seen not in ((0,) if early else (0,1,3,7,15,31))
                           or (gap and gap < (150 if early else 11000)))
            elif rate:
                invalid = (rate < (65 if k else 44) or seen not in (0,32,33,35,39,47,63,127)
                           or (gap and gap < max(rate*100,11978 if k else 10002)))
            else:
                invalid = seen & (seen+1) or (gap and gap<12000)
            if (invalid or seen>127 or matched & ~seen or matched & 32 or (seen and not gap)):
                raise ValueError('Invalid clock probe record')
            raw=[v if seen & (1<<i) else None for i,v in enumerate(row[6:13])]
            result['follow'][addr]=dict(issue_gap_us=gap or None, present=seen,
                matched=matched, identity=raw[:5], filter=raw[5], source=raw[6])
            if rate:
                result['follow'][addr]['rate_issue_100us'] = rate
    if xti or edges or follow:
        if 'pair_phase' not in result:
            raise ValueError('Audio build required')
        p = ask(24, 9)[26:60]
        attempted, valid = struct.unpack_from('<II',p,8)
        if (p[:2] != bytes((1,9)) or p[2] not in range(1,10) or p[3] > 3 or p[4] & ~p[3]
                or p[7] or any(p[32:]) or attempted >> 9 or valid & ~attempted):
            raise ValueError('Invalid XTI summary')
        samples = {}
        event = {}
        for k,addr in enumerate(('0x31','0x33')):
            first,last = struct.unpack_from('<II',p,16+8*k)
            if p[4] & (1<<k):
                if first > last:
                    raise ValueError('Invalid PLL poll timing')
                event[addr] = dict(first_status=p[5+k], first_us=first,last_us=last)
        phases = ('inherited','prepared','cold_reset','stream_reset','start_31','start_33',
                  'first_31','first_33','timeout')
        names = ('reset','gate','osc','domain','select','out0','out1','asp0','asp1',
                 'pll','fraction','pad0','pad1','pad2','pad3','pad4','pad5','pad14','pad22','pad35')
        for i,phase in enumerate(phases):
            if not valid & (1<<i):
                continue
            record = bytearray()
            for page in range(10+3*i,13+3*i):
                part = ask(24,page)[26:60]
                if part[:2] != bytes((1,page)):
                    raise ValueError('Invalid XTI page')
                record.extend(part[2:])
            if any(record[80:]):
                raise ValueError('Invalid XTI padding')
            words = dict(zip(names,struct.unpack_from('<20I',record)))
            words['field_19_16'] = (words['select'] >> 16) & 15
            samples[phase] = words
        result['xti'] = dict(mode=p[2], started=p[3], failed_mask=attempted ^ valid,
                             events=event, snapshots=samples)
        if edges:
            r, t = (ask(24, page)[26:60] for page in (37,38))
            if (r[:3] != bytes((1,37,p[2])) or t[:3] != bytes((1,38,p[2]))
                    or r[3] > 3 or r[4] > 3 or r[5] != p[3] or t[3:5] != r[4:6]
                    or any(r[26:]) or any(t[21:])):
                raise ValueError('Invalid or changing PLL edge capture')
            detail = {}
            for k,addr in enumerate(('0x31','0x33')):
                q = r[6+10*k:16+10*k]
                if q[0] > 6:
                    raise ValueError('Invalid reset record')
                start, power = struct.unpack_from('<II',t,5+8*k)
                detail[addr] = dict(reset=list(q[1:1+q[0]]), quiet=bool(r[3] & (1<<k)),
                                    reads=q[9], start_us=start if p[3] & (1<<k) else None,
                                    power_us=power if r[4] & (1<<k) else None,
                                    after_start=q[7] if p[2]==4 and q[9]>=2 else None,
                                    after_unmask=q[8] if p[2]==4 and q[9]>=3 else None)
            result['xti']['edges'] = detail
    return result


def timing_pages(page, flags):
    """Read nested counters together, allowing one window rollover."""
    cpu = page(93) if flags & 4 else None
    workload = page(94) if flags & 8 else None
    if cpu is not None and workload is not None:
        def matches(c):
            return (number(c, 2) == number(workload, 2)
                    and number(c, 6) == number(workload, 6)
                    and number(c, 26) == number(workload, 10)
                    and number(c, 14) - number(c, 18) == number(workload, 22)
                    and number(c, 10) >= number(workload, 14)
                    and number(c, 18) >= number(workload, 18))

        if not matches(cpu):
            cpu = page(93)
            if not matches(cpu):
                raise ValueError('CPU window changed during telemetry read')
    return cpu, workload


def decode_passes(raw, generation, scale, *, uac=None):
    """Classify all measured playing passes including partial timing windows."""
    if len(raw) != 34 or raw[:2] != bytes([1, 98]) or number(raw, 2) != generation:
        raise ValueError('Invalid or stale playback pass page')
    interval = number(raw, 6)
    if not scale or interval not in (125, 1000) or {1:1000, 2:125}.get(uac, interval) != interval:
        raise ValueError('Invalid playback pass interval')
    result = dict(interval_us=interval)
    for offset, key in ((10, 'ordinary'), (22, 'control')):
        count, peak, late = (number(raw, offset+i) for i in (0, 4, 8))
        if late > count or (not count and peak) or bool(late) != (peak >= interval*scale):
            raise ValueError('Inconsistent playback pass counters')
        result[key] = dict(count=count, peak_us=peak/scale if count else None, at_limit=late)
    return result


def decode_cpu(cpu, expected_generation, scale, *, uac=None):
    """Report the last complete window, preserving unavailable data as null."""
    if len(cpu) != 34 or cpu[:2] != bytes([1, 93]):
        raise ValueError("Invalid CPU page")
    generation, wall, usb, ring, render, work, frames, peak = (
        number(cpu, i) for i in range(2, 34, 4))
    if (generation != expected_generation or render > ring or usb + ring > work
            or work > wall or peak > wall or (not wall and frames)):
        raise ValueError("Inconsistent playback cycle window")
    if wall and frames and scale:
        # Timbre advertises one packet per full-speed frame (Class 1)
        # or per high-speed microframe (Class 2). Compare raw cycles
        # before converting to microseconds, including at the boundary.
        interval = {1: 1000, 2: 125}.get(uac)
        return dict(
            usb_interval_us=interval,
            peak_margin_us=(interval*scale-peak)/scale if interval else None,
            window_ms=wall/scale/1000, frames=frames, peak_pass_us=peak/scale,
            productive_pct=100*work/wall, usb_pct=100*usb/wall,
            render_pct=100*render/wall, ring_other_pct=100*(ring-render)/wall,
            other_productive_pct=100*(work-usb-ring)/wall,
            productive_cycles_per_frame=work/frames,
            render_cycles_per_frame=render/frames)
    return None


def decode_workload(raw, expected_generation, cpu=None):
    """Timing subsets measured within one self-contained PCM window."""
    if len(raw) != 34 or raw[:2] != bytes([1, 94]):
        raise ValueError("Invalid workload page")
    generation, wall, frames, packet, dsp, ring, ten, plain = (
        number(raw, i) for i in range(2, 34, 4))
    combined = packet + dsp + ring
    if (generation != expected_generation or combined > wall or ten + plain > frames
            or (not wall and frames)):
        raise ValueError("Inconsistent workload window")
    if not frames:
        return None
    result = dict(frames=frames, ten_frames=ten, plain_frames=plain,
                packet_pct=100*packet/wall, dsp_pct=100*dsp/wall,
                ring_other_pct=100*ring/wall, combined_pct=100*combined/wall,
                packet_cycles_per_frame=packet/frames, dsp_cycles_per_frame=dsp/frames,
                ring_other_cycles_per_frame=ring/frames, combined_cycles_per_frame=combined/frames)
    # timing_pages checked alignment. The DSP span is nested inside
    # render. Include its wrapper exactly once in packet + entire ring.
    if cpu is not None:
        overhead = number(cpu,18) - dsp
        result.update(render_overhead_pct=100*overhead/wall,
                      render_overhead_cycles_per_frame=overhead/frames,
                      packet_ring_pct=100*(combined+overhead)/wall,
                      packet_ring_cycles_per_frame=(combined+overhead)/frames)
    return result


def decode_shortage(raw, generation):
    """A changed valid PCM timestamp is positive evidence of later data."""
    if (len(raw)!=34 or raw[:2]!=bytes([1,100]) or not generation or
            number(raw,2)!=generation or number(raw,22)>320 or number(raw,26)>=6 or
            raw[31]>1 or any(raw[32:])):
        raise ValueError('Invalid first shortage or stream changed')
    return dict(packet=number(raw,6), packets_now=number(raw,10),
                pcm_age_us=number(raw,14), cursor_gap_us=number(raw,18),
                ahead_blocks=number(raw,22), queued_frames=number(raw,26),
                pair_phase=raw[30], later_pcm_observed=bool(raw[31]))


def decode_first_overrun(first, generation):
    """Page 95 latches context from the pass preceding the first EP7 flag."""
    if (len(first) != 34 or first[:2] != bytes([1, 95]) or number(first, 2) != generation
            or not number(first, 6) or not number(first, 22) & 4):
        raise ValueError("Invalid first overrun or stream changed")
    return dict(zip(("packet", "gap_us", "pair_phase", "last_register", "csr",
                     "prior_usb_cycles", "prior_ring_cycles"),
                    (number(first, i) for i in range(6, 34, 4))))


def decode_dsd(raw, generation):
    """DSD over DoP: what the host sends and what the converters do with it."""
    if raw is None or raw[0]==1:
        return None
    if (len(raw)!=34 or raw[:2]!=bytes([2,102]) or number(raw,2)!=generation or
            raw[6]>3 or raw[7]>15 or any(raw[18:])):
        raise ValueError("Invalid DSD status or stream changed")
    active=bool(raw[6]&2)
    return dict(found=bool(raw[6]&1), active=active, locked=active and raw[7]==15,
                events=list(raw[8:10]) if active else None,
                loss_db=[raw[10]/2,raw[12]/2] if active else None,
                unmarked_frames=number(raw,14))


def session_evidence(ask, *, trace_overrun=False, uac=None):
    """Read one consistent Session stop and stream generation. No physical sampling."""
    def page(n):
        body = ask(24, page=n)[26:60]
        if len(body) != 34 or body[0] not in ((1, 2) if n == 102 else (1,)) or body[1] != n:
            raise ValueError("Invalid session page")
        return body

    rx = cpu = workload = None
    r = page(52)
    if r[32] > 3 or r[18] > 3 or r[19] > 1 or r[33] > 1:
        raise ValueError("Invalid stop flags")
    stop = dict(start_us=number(r, 2), elapsed_us=number(r, 6), blocks=number(r, 10),
                cause={0: "none", 254: "download", 255: "stop"}.get(r[14], f"fault {r[14]}"),
                terminal=r[15], phase=r[16], address=r[17], reset_attempted=bool(r[19]),
                state=("none", "running", "complete", "incomplete")[r[32]],
                disable_requested=bool(r[33]))
    for chip, addr in enumerate(("0x31", "0x33")):
        i = 20 + 6 * chip
        count = int.from_bytes(r[i+4:i+6], "little")
        if count > 512:
            raise ValueError("Invalid status count")
        values = b''.join(page(53+16*chip+k)[2:] for k in range((count+31)//32))
        stop[addr] = dict(mask=r[i], power=r[i+1], stale=r[i+2], last=r[i+3],
                          truncated=bool(r[18] & (1 << chip)), status=list(values[:count]))
    try:
        timing = page(87)
    except ValueError as exc:
        if str(exc) != 'range':
            raise
    else:
        if number(timing, 2) != stop['start_us']:
            raise ValueError('Stop changed while reading timings')
        stop['asp_us'] = number(timing, 30) or None
        for i, addr in enumerate(('0x31', '0x33')):
            for k, name in enumerate(('request_us', 'first_us', 'done_us')):
                stop[addr][name] = number(timing, 6 + 12*i + 4*k) or None
        try:
            asp = page(88)
        except ValueError as exc:
            if str(exc) != 'range':
                raise
        else:
            if number(asp, 2) != stop['start_us'] or asp[6] > 15 or asp[15] > 15 or (not (asp[15] & 1) and any(asp[16:])):
                raise ValueError('Invalid serial clock capture')
            if asp[15] & 2:
                rx = page(92)
            cpu, workload = timing_pages(page, asp[15])
            if asp[15] & 1:
                stop['reader_fault'] = dict(rate=number(asp,16), generation=number(asp,20),
                                            ahead=number(asp,24), queued=number(asp,28),
                                            pcm_bits=asp[32], phase=asp[33])
            for i, addr in enumerate(('0x31', '0x33')):
                j = 7 + 4*i
                valid = asp[6] >> (2*i)
                stop[addr].update(asp_before=asp[j] if valid & 1 else None,
                                  asp_after=asp[j+1] if valid & 2 else None,
                                  mute=asp[j+2] if valid & 1 else None,
                                  old_power=asp[j+3] if stop[addr]['request_us'] else None)
    try:
        rails = page(89)
    except ValueError as exc:
        if str(exc) != 'range':
            raise
    else:
        if number(rails,2) != stop['start_us'] or max(rails[14:16]) > 1 or rails[16] > 8 or rails[17] > 1 or rails[18] > 9 or any(rails[31:]):
            raise ValueError('Invalid rail command capture')
        stop.update(lower3_us=number(rails,6) or None, lower4_us=number(rails,10) or None,
                    serial_parked=bool(rails[14]), post_stop_rom=bool(rails[15]),
                    exit_step=rails[16], exit_failed=bool(rails[17]),
                    exit_reason=rails[18], dma_before_disable=number(rails,19),
                    dma_after_disable=number(rails,23), dma_pending=number(rails,27))
    a, b = page(85), page(86)
    if number(a, 2) != number(b, 2) or page(52) != r:
        raise ValueError("Stream or shutdown changed during snapshot")
    stream = dict(zip(("generation", "quiet_blocks", "input_shortages", "late_shortages",
                       "underruns", "overruns", "min_blocks", "max_blocks"),
                      (number(a, i) for i in range(2, 34, 4))))
    try:
        guard = page(102)
    except ValueError as exc:
        if str(exc) != 'range':
            raise
        guard = None
    stream['dsd'] = decode_dsd(guard,stream['generation'])
    if stream["min_blocks"] > stream["max_blocks"] or not stream["generation"]:
        stream["min_blocks"] = stream["max_blocks"] = None
    if rx is not None:
        if number(rx,2) != stream["generation"]:
            raise ValueError("USB stream changed during endpoint sampling")
        stream["ep7"] = dict(zip(("packets","bytes","overrun_flags","data_error_flags",
                                   "gaps_200us","csr_or","dma_rate"),
                                  (number(rx,i) for i in range(6,34,4))))
        if stream['underruns']:
            try:
                detail = page(100)
            except ValueError as exc:
                if str(exc) != 'range':
                    raise
            else:
                stream['first_shortage'] = decode_shortage(detail,stream['generation'])
        if trace_overrun and stream["ep7"]["overrun_flags"]:
            first = page(95)
            stream["ep7"]["first"] = decode_first_overrun(first, stream["generation"])
    scale = number(b, 14)
    if workload is not None:
        stream["workload"] = decode_workload(workload, stream["generation"], cpu)
    if cpu is not None:
        stream["cpu"] = decode_cpu(cpu, stream["generation"], scale, uac=uac)
        try:
            history = page(98)
        except ValueError as exc:
            if str(exc) != 'range':
                raise
        else:
            stream['passes'] = decode_passes(history, stream['generation'], scale, uac=uac)
    stream.update(max_gap_us=number(b, 6)/scale if scale else None,
                  max_pre_publish_us=number(b, 10)/scale if scale else None,
                  ahead_blocks=number(b, 18), queued_frames=number(b, 22),
                  max_out_gap_us=number(b, 26))
    stop.update(quiet_consumed=int.from_bytes(b[30:32], "little"),
                quiet_published=int.from_bytes(b[32:34], "little"))
    if max(stop['quiet_consumed'], stop['quiet_published']) > 400:
        raise ValueError("Invalid silent DMA progress")
    return dict(stop=stop, stream=stream)


def bank_reference(path):
    """Read only the two settings sectors from a local comparison file."""
    from .control_files import local
    file = local(path, inside=True)
    error = 'Use an 8 KiB bank pair or a 256 KiB flash backup'
    if not file.is_file():
        raise ValueError(error)
    with file.open('rb') as source:
        size = source.seek(0, 2)
        if size not in (8192, 0x40000):
            raise ValueError(error)
        source.seek(0x36000 if size == 0x40000 else 0)
        pair = source.read(8192)
        if len(pair) != 8192 or source.seek(0, 2) != size:
            raise ValueError('Incomplete or changing bank backup')
    return [(f'{zlib.crc32(page):08x}', 'erased' if page == b'\xff'*4096 else 'nonblank')
            for page in (pair[:4096], pair[4096:])]


def bank_evidence(ask):
    """Decode cached boot measurements. Never issue a direct flash operation."""
    banks = {}
    states = ('invalid', 'skipped', 'refused', 'unstable', 'erased', 'nonblank')
    for bank, page in enumerate((90, 91)):
        data = ask(24, page=page)[26:60]
        if (len(data)!=34 or data[:2]!=bytes((1,page)) or not 1<=data[2]<=5
                or data[3]>32 or data[28]>7 or any(data[29:])):
            raise ValueError('Invalid bank report')
        state, count = data[2:4]
        a,b,begin,read,end,last = struct.unpack_from('<6I', data, 4)
        if ((state==1 and count) or (state==2 and count>=32)
                or (bank and ((state==1) != (banks['A']['status'] in ('skipped','refused'))))
                or (count<16 and a) or (count<32 and b)
                or (not count and any(data[12:29])) or (count==1 and data[28])
                or (last!=read and not data[28]&2)
                or (state>=3 and (count!=32 or (a==b)!=(state!=3)))
                or (state==4 and a!=zlib.crc32(b'\xff'*4096))):
            raise ValueError('Inconsistent bank observations')
        banks['AB'[bank]] = dict(offset=hex(0x36000+4096*bank), status=states[state],
            reads=count, crc32=[f'{x:08x}' for x in (a,b)] if count==32 else None,
            raw_results=dict(begin=begin, read=read, end=end, last_read=last,
                             changed_mask=data[28]) if count else None)
    return banks
