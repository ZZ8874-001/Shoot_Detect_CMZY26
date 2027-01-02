"""Replay the 2027-01-01 optical recordings. No firmware or capture writes.

Run py -3 -B tools/replay_gate_dsp.py. Requires NumPy, SciPy and Matplotlib.
All decisions use samples only. Labels are used for evaluation and calibration.
"""
from pathlib import Path
import csv
import json
import math

import numpy as np
from scipy import signal

import analyze_recorded_waveforms as prior


ROOT = Path(__file__).resolve().parents[1]
INPUT = ROOT / "tools/waveform_recorder/captures"
OUTPUT = ROOT / "Docs/Analysis/GateDSP_40"
FS = 100_000
FIR = np.array([13, 30, 42, 30, 13]) / 128
FILTERS = {
    "raw": np.ones(1),
    "SG7": signal.savgol_coeffs(7, 2),
    "MA3": np.ones(3) / 3,
    "triangle5": np.array([1, 2, 3, 2, 1]) / 9,
    "FIR5": FIR,
}
GRID = np.linspace(-.12, .12, 17)
# Thresholds in ADC codes, estimated from this dataset, not a production calibration.
THRESHOLDS = {4: 24., 16: 36.}
SENSITIVE = {4: 24., 16: 16.}


def inputs():
    recorded = ROOT / "Docs/Analysis/Waveform_20270101/INPUT_SHA256SUMS"
    hashes = {name: digest for digest, name in
              (line.split("  ", 1) for line in recorded.read_text(encoding="utf-8").splitlines())}
    caps, manifest = prior.read_captures(INPUT / "20270101")
    if {"20270101/" + m["file"]: m["sha256"] for m in manifest} != hashes:
        raise ValueError("Input set differs from the original 64-capture analysis")
    if any(c["row"]["sample_hz"] != FS for c in caps):
        raise ValueError("Unexpected sampling rate")
    return caps, hashes


def filtered(x, kernel=FIR):
    # Centered, integer-rounded for the proposed FIR5. Ignore the padded endpoints.
    if kernel is None:
        return signal.sosfiltfilt(signal.butter(3, 14000, fs=FS, output="sos"), 2048.-x)
    r = len(kernel) // 2
    y = np.convolve(np.pad(2048. - x, r, mode="edge"), kernel, mode="valid")
    return np.floor(y + .5) if kernel is FIR else y


def differences(y, w):
    # Output at index k compares y[k:k+w] with y[k-w:k]. Split is at k-0.5.
    s = np.r_[0., y.cumsum()]
    d = np.zeros(len(y))
    d[w:len(y)-w+1] = (s[2*w:] - 2*s[w:-w] + s[:-2*w]) / w
    return d


def candidates(y, thresholds=THRESHOLDS, guard=False):
    # Equivalent to retaining the largest absolute peak in each threshold crossing.
    peaks = []
    for w, floor in thresholds.items():
        d = differences(y, w)
        for sign in (1, -1):
            mask = sign*d >= floor
            starts = np.flatnonzero(mask & ~np.roll(mask, 1))
            stops = np.flatnonzero(mask & ~np.roll(mask, -1)) + 1
            for lo, hi in zip(starts, stops):
                k = lo + np.argmax(sign*d[lo:hi])
                peaks.append((int(k), sign, abs(d[k])))
    last = None
    pairs = []
    for k, sign, size in sorted(peaks):
        if (guard and sign < 0 and last is not None and last[1] > 0
                and k-last[0] <= 1800 and size < .25*last[2]):
            continue
        if last is not None and sign == last[1]:
            if size > last[2] or k-last[0] > 1800:
                last = k, sign, size
            continue
        if sign < 0 and last is not None and 30 <= k-last[0] <= 1800:
            pairs.append((last[0], k))
        last = k, sign, size
    return pairs


def measure(y, pair):
    i, j = pair
    width0 = j - i
    offset = max(6, round(.12 * width0))
    if i < offset + 6 or j + offset + 6 >= len(y):
        return None
    edges = []
    for k, direction in ((i, 1), (j, -1)):
        a, b = (float(np.median(y[t-2:t+3])) for t in (k-offset, k+offset))
        if direction * (b - a) <= 0:
            return None
        levels = np.array([a + f * (b-a) for f in (.1, .3, .5, .7, .9)])
        times = np.array([prior.crossing(y, q, direction, k-offset-2, k+offset+2, k-.5)
                          for q in levels])
        if not np.all(np.diff(times) > 0):
            return None
        edges.append((a, b, times))
    (pre, top, entry), (end, post, exit_) = edges
    widths = exit_[::-1] - entry
    w = widths[2]
    if w < 30 or w > 1800:
        return None
    a1, a2 = top - pre, end - post
    shape = []
    for a, b, times in edges:
        coords = times[2] + GRID*w
        if coords[0] < 2 or coords[-1] > len(y)-3:
            return None
        shape.append((np.interp(coords, np.arange(len(y)), y)-a)/(b-a))
    # Fraction of the internal pulse region above a low local contrast threshold.
    interior = y[math.ceil(entry[2]+.15*w):math.floor(exit_[2]-.15*w)]
    fill = np.mean(interior > pre+.30*a1)
    ret = dict(in_sample=entry[2], out_sample=exit_[2], w50=w,
               w357=widths[1:4].mean(), w30=widths[1], w70=widths[3],
               entry_us=10*(entry[-1]-entry[0]), exit_us=10*(exit_[-1]-exit_[0]),
               amp_in=a1, amp_out=a2, jump_ratio=a2/a1, fill=fill,
               pre_to_post=(pre-post)/a1, drop=(top-end)/a1,
               edge_ratio=(entry[-1]-entry[0]+exit_[-1]-exit_[0])/(2*w),
               asymmetry=(exit_[-1]-exit_[0])/(entry[-1]-entry[0]),
               shape=np.array(shape))
    return ret


def tone_check(x, m):
    """Unfiltered, three 32-point windows. A missing cue doesn't veto the event."""
    margin = min(180, round(.20*m["w50"]))
    centers = (m["in_sample"]-margin-16, .5*(m["in_sample"]+m["out_sample"]),
               m["out_sample"]+margin+16)
    a = np.array([round(t)-16 for t in centers])
    if a.min() < 0 or a.max()+32 > len(x) or m["w50"] < 38:
        m["cue"] = "unknown"
        return
    data = x[a[:, None]+np.arange(32)].astype(float)
    window = np.hanning(33)[:-1]
    z = 2*window*np.exp(-2j*np.pi*31700*np.arange(32)/FS)/window.sum()
    before, inside, after = abs((data-data.mean(axis=1, keepdims=True)) @ z)
    ratio = inside / max(.01, math.sqrt(before*after))
    m.update(pre31=before, mid31=inside, post31=after, R31=ratio)
    if min(before, after) < 7 or max(before, after) > 1.7*min(before, after):
        m["cue"] = "unknown"
    else:
        m["cue"] = "support" if ratio < .5 else "review" if ratio > .75 else "unknown"


def check(m, template, sensitive=False):
    if m is None:
        return "incomplete"
    # Both transitions are normalized by local levels, including the recovery overshoot.
    rms = np.sqrt(np.mean((m["shape"] - template)**2, axis=1))
    m["shape_rms"] = float(max(rms))
    can_rescue = sensitive and m["shape_rms"] <= .05 and .75 <= m["jump_ratio"] <= 1.30
    if min(m["amp_in"], m["amp_out"]) < (50 if can_rescue else 80):
        return "contrast"
    min_fill = .5 if sensitive and m["w50"] > 200 and m["drop"] > .15 else .8
    if not .55 <= m["jump_ratio"] <= 1.6 or m["fill"] < min_fill:
        return "interior"
    if not .45 <= m["asymmetry"] <= 2.2 or not .035 <= m["edge_ratio"] <= .17:
        return "edges"
    if m["shape_rms"] > .10:
        return "shape"
    # The tone is recorded only after all decisions. Neither a gate nor a rescue.
    m["tail"] = bool(m["pre_to_post"] > .025 and m["pre_to_post"]*m["amp_in"] > 8)
    return "pass"


def replay(x, template=None, kernel=FIR, sensitive=False, guard=True):
    y = filtered(x, kernel)
    pairs = candidates(y, SENSITIVE if sensitive else THRESHOLDS, sensitive and guard)
    events = []
    for pair in pairs:
        m = measure(y, pair)
        status = check(m, template, sensitive) if template is not None else "unscored"
        if m is not None:
            tone_check(x, m)
        events.append((status, m))
    return events


def get_template(caps):
    # All labeled sweep positives, including the slow shots. No repeat-session fit.
    shapes = {}
    for c in caps:
        r = c["row"]
        if r["status"] == "valid" and r["session"].startswith("7cad"):
            events = replay(c["x"])
            if len(events) == 1 and events[0][1] is not None:
                shapes[r["shot"]] = events[0][1]["shape"]
    return shapes, np.median(list(shapes.values()), axis=0)


def real_events(caps, shapes, template):
    rows = []
    for c in caps:
        r = c["row"]
        ref = template
        if r["session"].startswith("7cad") and r["shot"] in shapes:
            ref = np.median([s for shot, s in shapes.items() if shot != r["shot"]], axis=0)
        events = replay(c["x"], ref)
        sensitive = replay(c["x"], ref, sensitive=True)
        unguarded = replay(c["x"], ref, sensitive=True, guard=False)
        accepted = [m for status, m in events if status == "pass"]
        row = {k: r[k] for k in ("session", "shot", "status", "v_ref_mps")}
        row.update(pairs=len(events), passed=len(accepted), reasons=",".join(e[0] for e in events))
        row.update(sensitive_pairs=len(sensitive), sensitive_pass=sum(s=="pass" for s, _ in sensitive))
        row["unguarded_pass"] = sum(s=="pass" for s, _ in unguarded)
        if len(accepted) == 1:
            row.update({k: v for k, v in accepted[0].items() if k != "shape"})
        rows.append(row)
    return rows


def spectrum(caps, rows):
    pre = np.array([c["x"][:350] for c in caps if c["row"]["status"] == "valid"], float)
    f, psd = signal.periodogram(pre, FS, window="hann", detrend="constant")
    info = {"main_kHz": np.percentile(f[np.argmax(psd, axis=1)]/1e3, [0, 50, 100])}
    for a, b in [(29000, 34000), (37000, 41000)]:
        frac = psd[:, (f >= a) & (f < b)].sum(axis=1)/psd.sum(axis=1)
        info[f"power_pct_{a}_{b}"] = np.percentile(100*frac, [0, 50, 100])
    # The aligned average estimates a coherent component only. No noise-subtracted
    # transfer function is inferred from these output-only measurements.
    for label, lo, hi in (("slow", 0, 8), ("target", 13.9, 15), ("fast", 24, 40)):
        edges = []
        for c, r in zip(caps, rows):
            if r["status"] != "valid" or r["passed"] != 1 or not lo <= r["v_ref_mps"] < hi:
                continue
            dx = np.diff(c["x"].astype(float))
            for key, sign in (("in_sample", -1), ("out_sample", 1)):
                i = round(r[key])
                edges.append(sign*dx[i-48:i+48]*np.hanning(96))
        p = abs(np.fft.rfft(np.mean(edges, axis=0)))**2
        p[1:-1] *= 2
        info[label] = {"n_edges": len(edges), "f95_kHz":
                       np.fft.rfftfreq(96, 1/FS)[np.searchsorted(p.cumsum(), .95*p.sum())]/1e3}
    return info, f, psd


def speed_models(v, repeat, widths):
    stats = {}
    for method, w in widths.items():
        for lo, hi, affine in [(8, 40, True), (12, 40, True), (12, 18, False), (14, 15, False)]:
            train = ~repeat & (v >= lo) & (v < hi)
            if not np.all(np.isfinite(w[train])):
                continue
            l0, delta = prior.fit(v[train], w[train], affine)
            pred = l0/(w-delta)
            name = f"{method}_{lo}_{hi}"
            stats[name] = dict(length_mm=l0, delta_us=1000*delta, nfit=int(train.sum()),
                               repeat14=prior.error_stats(v[repeat], pred[repeat]))
            if affine:
                cv = np.full(len(v), np.nan)
                for g in np.unique(np.floor(v[train]/2)):
                    test = train & (np.floor(v/2) == g)
                    keep = train & ~test
                    length, delay = prior.fit(v[keep], w[keep], True)
                    cv[test] = length/(w[test]-delay)
                stats[name]["sweep_group_out"] = prior.error_stats(v[train], cv[train])
                stats[name]["sweep_8_12"] = prior.error_stats(v[(v>=8)&(v<12)],
                                                              (cv if lo==8 else pred)[(v>=8)&(v<12)])
    return stats


def line5_width(y, m):
    """Least squares local midpoint on 5 points. Used only to compare timestamps."""
    estimates = []
    offsets = np.arange(-2, 3)
    for key in ("in_sample", "out_sample"):
        t = m[key]
        i = round(t)
        yy = y[i+offsets]
        slope = np.dot(yy, offsets)/10
        if abs(slope) < 1e-6:
            return np.nan
        level = np.interp(t, np.arange(len(y)), y)
        estimates.append(i + (level - yy.mean())/slope)
    return estimates[1] - estimates[0]


def compare_filters(caps, rows):
    valid = [c for c in caps if c["row"]["status"] == "valid" and c["row"]["v_ref_mps"] >= 8]
    v = np.array([c["row"]["v_ref_mps"] for c in valid])
    repeat = np.array([c["row"]["session"].startswith("6936") for c in valid])
    # Paired comparison at identical, blind FIR5 coarse locations isolates fine timing.
    pairs = [candidates(filtered(c["x"]))[0] for c in valid]
    widths = {}
    noise = {}
    entries = []
    for label, kernel in {**FILTERS, "Butter3x2": None}.items():
        q = np.stack([filtered(c["x"], kernel)[30:320] for c in caps if c["row"]["status"]=="valid"])
        rms = np.std(q, axis=1, ddof=1)
        if kernel is None:
            response = abs(signal.sosfreqz(signal.butter(3, 14000, fs=FS, output="sos"),
                                            worN=[5000, 10000, 31700, 39000], fs=FS)[1])**2
        else:
            response = abs(signal.freqz(kernel, worN=[5000, 10000, 31700, 39000], fs=FS)[1])
        noise[label] = {"rms_codes": np.percentile(rms, [0, 50, 100]),
                        "dB_5_10_31p7_39": 20*np.log10(response)}
        data = [measure(filtered(c["x"], kernel), p) for c, p in zip(valid, pairs)]
        if label == "FIR5":
            widths["FIR5_line5"] = .01*np.array([line5_width(filtered(c["x"]), m)
                                                 for c,m in zip(valid, data)])
        for key in (("w50", "w357", "w30", "w70") if label == "FIR5" else ("w50",)):
            widths[label+"_"+key] = .01*np.array([m[key] if m else np.nan for m in data])
    widths["previous_SG7"] = np.array([c["row"]["width_local50_ms"] for c in valid])
    models = speed_models(v, repeat, widths)
    case = models["FIR5_w50_12_40"]
    for r, w in zip([r for r in rows if r["status"]=="valid" and r["v_ref_mps"]>=8],
                    widths["FIR5_w50"]):
        pred = case["length_mm"]/(w-case["delta_us"]/1000)
        r["analysis_v12fit"] = pred
        r["analysis_ref_error_pct"] = 100*(pred/r["v_ref_mps"]-1)
        if r["session"].startswith("6936"):
            entries.append((r["v_ref_mps"], pred, w*1000))
    return noise, models, np.array(entries)


def summary(rows):
    valid = [r for r in rows if r["status"] == "valid"]
    groups = {"valid": valid, "slow": [r for r in valid if r["v_ref_mps"] < 8],
              "speed": [r for r in valid if r["v_ref_mps"] >= 8],
              "repeat14": [r for r in valid if r["session"].startswith("6936")],
              "invalid": [r for r in rows if r["status"] != "valid"]}
    report = {}
    for name, group in groups.items():
        matched = [r for r in group if r["passed"] == 1]
        stats = {"n": len(group), "exactly_one": len(matched),
                 "multiple": sum(r["passed"] > 1 for r in group),
                 "tail": sum(r.get("tail", False) for r in matched),
                 "cue_support": sum(r.get("cue")=="support" for r in matched)}
        for key in ("w50", "entry_us", "exit_us", "amp_in", "amp_out", "jump_ratio",
                    "edge_ratio", "shape_rms", "drop", "pre_to_post", "pre31", "mid31", "post31", "R31"):
            stats[key] = np.percentile([r.get(key, np.nan) for r in matched], [0, 50, 100])
        report[name] = stats
    return report


def stress(caps, rows, template, sensitive=False):
    """Counts are deterministic challenge cases, not probabilities in service."""
    rng = np.random.default_rng(1440)
    # Offline intervention, independent of the five-point detector under test.
    remove31 = signal.firwin(101, [28000, 35000], pass_zero="bandstop", fs=FS)
    results = {}

    def trial(label, x, expected=None, ref_width=None):
        out = results.setdefault(label, dict(n=0, any_pair=0, any_shape=0, any_support=0,
                                             tail=0, review=0, unknown=0,
                                             exact_match=0, delta_width_us=[]))
        events = replay(np.clip(np.rint(x), 0, 4095), template, sensitive=sensitive)
        good = [m for state, m in events if state == "pass"]
        out["n"] += 1
        out["any_pair"] += bool(events)
        out["any_shape"] += bool(good)
        out["tail"] += any(m["tail"] for m in good)
        for status, key in (("support", "any_support"), ("review", "review"), ("unknown", "unknown")):
            out[key] += any(m["cue"] == status for m in good)
        if expected is not None and len(good) == 1:
            a, b = good[0]["in_sample"], good[0]["out_sample"]
            if abs(.5*(a+b)-expected) <= max(5, .1*ref_width):
                out["exact_match"] += 1
                out["delta_width_us"].append(10*(b-a-ref_width))

    def background(n):
        return 2048 + 15*np.sin(2*np.pi*.317*np.arange(n)+rng.uniform(0, 2*np.pi)) + rng.normal(0, 4, n)

    for c, row in zip(caps, rows):
        if row["status"] != "valid":
            continue
        x = c["x"].astype(float)
        trial("pre350", x[:350])
        center = (row["in_sample"]+row["out_sample"])/2
        w = row["w50"]
        suppressed = np.convolve(np.pad(x, 50, mode="reflect"), remove31, mode="valid")
        trial("remove31", suppressed, center, w)
        for f in (31700, 39000):
            stable = 50*np.sin(2*np.pi*f*np.arange(len(x))/FS+.35)
            trial(f"remove31_fixed{f}", suppressed+stable, center, w)
            trial(f"remove31_weak{f}", suppressed+.875*filtered(suppressed)+stable, center, w)
        for phase in np.arange(8)*np.pi/4:
            trial("add39_50", x+50*np.sin(2*np.pi*.39*np.arange(len(x))+phase), center, w)
        # Attenuate the slowly varying component only. Background and front-end model
        # are intentionally held fixed. A separate test mixes in unblocked light.
        for gain in (.25, .125):
            trial("attenuate_"+str(gain), x+(1-gain)*filtered(x), center, w)
        trial("mix_open_75pct", .25*x+.75*background(len(x)), center, w)
        # Mimic the smooth part of a shot with no modulation of the HF background.
        trial("shape_only", background(len(x))-filtered(x))
        if row["v_ref_mps"] >= 24:
            # Compress a filtered measured profile to ~42 samples. The analog bandwidth
            # does not physically scale in this way. This is strictly an indexing test.
            grid = np.arange(600)
            for phase in np.arange(12)/12:
                ct = 250+phase
                profile = np.interp((grid-ct)*w/42+center, np.arange(len(x)), filtered(x))
                trial("rescaled42", background(600)-profile, ct, 42)
    n = np.arange(1500)
    for _ in range(100):
        base = background(len(n))
        amp = rng.uniform(140, 700)
        start = rng.integers(240, 550)
        width = rng.integers(50, 240)
        t = n-start
        trial("short_spike", base-amp*((t>=0)&(t<rng.integers(1, 6))))
        trial("step", base-amp*(t>=0))
        trial("rectangle", base-amp*((t>=0)&(t<width)))
        trial("flicker", base-amp/2*np.sin(2*np.pi*rng.choice([100, 120])*n/FS+rng.uniform(0, 2*np.pi)))
        trial("burst39", base+amp*np.sin(2*np.pi*.39*n+rng.uniform(0, 2*np.pi))*((t>=0)&(t<width)))
        # Same scale of transitions as a ball, but no overshoot or change in 31.7 kHz.
        slope = np.log(9)/(.09*width)
        trial("smooth_rectangle", base-.5*amp*(np.tanh(t*slope)-np.tanh((t-width)*slope)))
    for result in results.values():
        delta = result.pop("delta_width_us")
        if delta:
            result["abs_width_change_p95_us"] = float(np.percentile(np.abs(delta), 95))
    return results


def burst_test(template):
    """Synthetic, known timing, 50 Hz. Not a replay of actual consecutive shots."""
    out = {}
    for width, taus in [(115, [10]), (1700, [7, 10, 55])]:
        n = np.arange(12000)
        starts = np.arange(500, 10500, 2000)
        g = np.log(9)/(.085*width)
        z = sum(.5*(np.tanh(g*(n-k))-np.tanh(g*(n-k-width))) for k in starts)
        for tau in taus:
            pole = np.exp(-1/(100*tau))
            x = 2048-660*signal.lfilter([1, -1], [1, -pole], z)+15*np.sin(2*np.pi*.317*n)*(1-z)
            for mode in (False, True):
                events = replay(np.rint(x), template, sensitive=mode)
                centers = [.5*(m["in_sample"]+m["out_sample"]) for s,m in events if s=="pass"]
                out[f"width{width}_tau{tau}_sensitive{int(mode)}"] = {
                    "count": len(centers), "all_matched": len(centers)==5 and
                    bool(np.allclose(centers, starts+width/2, atol=.1*width)),
                    "states": [s for s,_ in events]}
    return out


def draw(caps, rows, f, psd, entries):
    import matplotlib.pyplot as plt
    from matplotlib import font_manager
    available = {ff.name for ff in font_manager.fontManager.ttflist}
    for name in ("Microsoft YaHei", "Noto Sans CJK SC", "PingFang SC", "SimHei"):
        if name in available:
            plt.rcParams["font.family"] = name
            break
    blue, teal, orange, dark = "#3563a1", "#007e76", "#c35424", "#1a344d"
    plt.rcParams.update({"axes.unicode_minus": False, "font.size": 10, "axes.labelcolor": dark,
                         "axes.titlecolor": dark, "xtick.color": dark, "ytick.color": dark})
    fig, panels = plt.subplots(2, 2, figsize=(13, 8.5))
    fig.subplots_adjust(left=.076, right=.979, top=.865, bottom=.109, wspace=.235, hspace=.47)
    fig.text(.03, .942, "单光门实录  /  从原始波形分离计时与过球证据", fontsize=19, weight="bold", color=dark)
    for ax in panels.flat:
        ax.spines[:].set_visible(False)
        ax.tick_params(length=0, pad=5)
        ax.grid(axis="y", color="#dfe7ef", lw=.8)
        ax.set_axisbelow(True)
    a, b, c, d = panels.flat
    a.set_title("A    56 发预触发频谱与五点滤波", loc="left", pad=12, fontweight="bold")
    a.axvspan(29, 34, color=teal, alpha=.11)
    a.axvspan(37, 41, color=orange, alpha=.1)
    a.plot(f/1e3, 10*np.log10(np.median(psd, axis=0)*1e3+1e-12), color=blue, lw=1.55, label="原始谱中位数")
    freq, resp = signal.freqz(FIR, fs=FS, worN=f)
    a.plot(freq/1e3, 10*np.log10(np.median(psd, axis=0)*1e3*abs(resp)**2+1e-12), color=teal,
           lw=1.4, label="按滤波响应推算")
    a.text(31.7, 27, "31.7", ha="center", color=teal)
    a.text(39, 6, "39", ha="center", color=orange)
    a.set(xlim=(0, 50), ylim=(-65, 35), xlabel="频率 (kHz)", ylabel="功率谱密度 (dB，基准 1 码²/kHz)")
    a.legend(frameon=False, loc="lower left", fontsize=9)
    b.set_title("B    原始波形的 31.7 kHz 分量随遮光减弱", loc="left", pad=12, fontweight="bold")
    good = [(r, cap) for r, cap in zip(rows, caps) if r["status"]=="valid"]
    lines = np.array([[r[k] for k in ("pre31", "mid31", "post31")] for r,_ in good])
    b.plot([0, 1, 2], lines.T, color=blue, lw=.8, alpha=.16)
    med = np.median(lines, axis=0)
    b.plot([0,1,2], med, "o-", color=teal, lw=2.7)
    for x, y in enumerate(med):
        b.text(x, y+2.95, f"{y:.2f}", color=teal, ha="center", fontweight="bold")
    b.set(xlim=(-.15, 2.15), ylim=(0, 20), xticks=[0, 1, 2],
          xticklabels=["入沿前", "遮光中段", "出沿后"], ylabel="32 点加窗幅度 (码)")
    b.set_xlabel("每条细线对应一发，粗线为中位数")
    c.set_title("C    对齐局部 50% 交点后的入沿形状", loc="left", pad=12, fontweight="bold")
    for low, high, color, label in [(0,8,orange,"<8"), (8,18,teal,"8–18"), (18,40,blue,"18–27.75")]:
        profiles = []
        for r, cap in good:
            if low <= r["v_ref_mps"] < high:
                y = filtered(cap["x"])
                m = measure(y, candidates(y)[0])
                profiles.append(m["shape"][0])
        c.plot(GRID*100, np.array(profiles).T, color=color, lw=1, alpha=.25)
        c.plot(GRID*100, np.median(profiles, axis=0), color=color, lw=1.9, label=label+" m/s")
    c.set(xlabel="相对入沿位置 / 遮光宽度 (%)", ylabel="局部归一化幅度", ylim=(-.08, 1.13), xlim=(-12,12))
    c.legend(frameon=False, loc="upper left", fontsize=9)
    d.set_title("D    约 14 m/s 留出会话的逐发偏差", loc="left", pad=12, fontweight="bold")
    error = (entries[:, 1]/entries[:, 0]-1)*100
    d.axhline(0, color=dark, lw=.8)
    d.bar(np.arange(1, len(error)+1), error, color=[teal if e>=0 else blue for e in error], width=.66)
    d.set(xlabel="6936 会话发号", ylabel="相对下游读数的偏差 (%)", xticks=np.arange(1,17), ylim=(-1.85,1.85))
    fig.text(.033, .026, "100 kS/s  ·  56 条有效标注  ·  D 图用扫速会话 ≥12 m/s 的 24 发拟合，16 发重复会话均未参与拟合。"
             "参考仪在下游约 50 mm。", color="#465d74", fontsize=10)
    fig.savefig(OUTPUT/"gate_evidence.png", dpi=150)
    plt.close(fig)


def fast_fft(caps, rows):
    """Compare equal 400-sample raw windows, with a separate short-window control."""
    import matplotlib.pyplot as plt
    freq = np.fft.rfftfreq(400, 1/FS)
    win = signal.windows.hann(400, sym=False)
    spectra, data = {}, []
    fastest = None
    for cap, r in zip(caps, rows):
        if r["status"] != "valid" or r["v_ref_mps"] < 24:
            continue
        x = cap["x"].astype(float)
        start = math.floor(r["in_sample"]) - 450
        assert start >= 0 and r["out_sample"] + 50 < len(x)-400
        info = dict(shot=r["shot"], speed_mps=r["v_ref_mps"],
                    entry_sample=r["in_sample"], exit_sample=r["out_sample"],
                    pre31_short=r["pre31"], mid31_short=r["mid31"], post31_short=r["post31"])
        for label, first in (("first", 0), ("pre", start), ("late", len(x)-400)):
            part = x[first:first+400]
            amp = abs(np.fft.rfft((part-part.mean())*win))*2/win.sum()
            power = amp**2
            power[[0,-1]] *= .5
            amp[[0,-1]] *= .5
            peak = int(np.argmax(amp[1:])+1)
            info[label+"_start"] = first
            info[label+"_peak_hz"] = freq[peak]
            info[label+"_peak_codes"] = amp[peak]
            info[label+"_39_codes"] = amp[156]
            for lo, hi in [(29,34), (37,41)]:
                info[f"{label}_{lo}_{hi}_pct"] = 100*power[(freq>=1000*lo)&(freq<1000*hi)].sum()/power.sum()
            spectra[f"{label}_{r['shot']}"] = amp
        data.append(info)
        if fastest is None or r["v_ref_mps"] > fastest[1]["v_ref_mps"]:
            fastest = (x, r, start)
    with (OUTPUT/"fast_fft.csv").open("w", encoding="utf-8", newline="") as file:
        table = csv.DictWriter(file, fieldnames=list(data[0]))
        table.writeheader()
        table.writerows(data)
    np.savetxt(OUTPUT/"fast_fft_bins.csv", np.column_stack([freq, *spectra.values()]),
               delimiter=",", header="frequency_hz,"+",".join(spectra), comments="", fmt="%.8f")
    x, r, start = fastest
    fig = plt.figure(figsize=(12.8, 7.7))
    gs = fig.add_gridspec(2, 2, height_ratios=[.85, 1.18], left=.075, right=.975,
                          top=.863, bottom=.128, hspace=.57, wspace=.21)
    a,b,c = fig.add_subplot(gs[0,:]), fig.add_subplot(gs[1,0]), fig.add_subplot(gs[1,1])
    teal, dark, rust = "#00796e", "#193653", "#b45022"
    fig.text(.035, .94, "快速过球前的背景频谱  /  扫速会话第 41–46 发", fontsize=18, weight="bold", color=dark)
    for ax in (a,b,c):
        ax.spines[:].set_visible(False)
        ax.set_axisbelow(True)
        ax.grid(axis="y", color="#dce4ed", lw=.8)
        ax.tick_params(length=0, pad=5)
    a.set_title("第 45 发  ·  27.747 m/s  ·  原始差分 ADC", loc="left", pad=9, fontweight="bold")
    a.plot(np.arange(len(x))*.01, x, lw=.8, color=dark)
    for first, label, color in [(start, "入沿前 4 ms", teal), (len(x)-400, "包尾 4 ms", "#4565a1")]:
        a.axvspan(first*.01, first*.01+4, color=color, alpha=.12)
        a.text(first*.01+2, 1580, label, ha="center", color=color, weight="bold")
    a.axvspan(.01*(start+400), .01*r["in_sample"], color=rust, alpha=.13)
    a.text(6.2, 1770, "入沿前留 0.5 ms 保护段", color=rust)
    a.set(xlabel="包内时间 (ms)", ylabel="ADC 码", xlim=(0,20), ylim=(1320,2210))
    b.set_title("入沿前 400 点的单边幅度谱", loc="left", pad=10, fontweight="bold")
    for q in data:
        isfast = q["shot"] == r["shot"]
        b.plot(freq/1000, spectra[f"pre_{q['shot']}"], color=teal if isfast else "#7796b8",
               alpha=1 if isfast else .52, lw=1.65 if isfast else .9, zorder=5 if isfast else 3)
    b.axvline(39, color=rust, ls="--", lw=1)
    b.text(29.5, 13.7, "31.50–31.75", ha="right", color=teal)
    b.text(40, 10, "39", color=rust)
    b.set(xlim=(0, 50), ylim=(0, 16), xlabel="频率 (kHz)   ·   深绿色为第 45 发", ylabel="峰值幅度 (码)")
    c.set_title("同一包的遮光前、中、后三个等长短窗", loc="left", pad=10, fontweight="bold")
    xx = np.arange(len(data))
    for k, label, color, shift in [("pre","前","#4565a1",-.25), ("mid","中",rust,0), ("post","后",teal,.25)]:
        c.bar(xx+shift, [q[k+"31_short"] for q in data], .23, color=color, label=label)
    c.set(xticks=xx, xticklabels=[str(q["shot"]) for q in data], xlabel="发号",
          ylabel="31.7 kHz 加窗幅度 (码)", ylim=(0,21))
    c.legend(loc="upper right", frameon=False, ncol=3)
    fig.text(.033, .034, "左图  ·  去均值，周期 Hann 窗，100 kS/s，频点间隔 250 Hz。右图  ·  每段 32 点单频投影，"
             "用于比较局部幅度，无法据此确定干扰来源。", fontsize=10, color="#43556a")
    fig.savefig(OUTPUT/"fast_fft.png", dpi=148)
    plt.close(fig)
    return data


def main():
    caps, manifest = inputs()
    shapes, template = get_template(caps)
    rows = real_events(caps, shapes, template)
    info, f, psd = spectrum(caps, rows)
    filters, models, entries = compare_filters(caps, rows)
    report = dict(count=len(caps), template_n=len(shapes), phase=GRID, template=template,
                  stats=summary(rows), spectrum=info, filters=filters, calibration=models,
                  stress=stress(caps, rows, template), sensitive_stress=stress(caps, rows, template, True),
                  burst=burst_test(template))
    for mode in ("passed", "sensitive_pass", "unguarded_pass"):
        report[mode] = sum(r[mode]==1 and r["status"]=="valid" for r in rows)
    baseline = [c["x"][:350] for c in caps if c["row"]["status"]=="valid"]
    report["max_pre_d"] = {w: max(np.max(abs(differences(filtered(x),w)[20:-20]))
                                   for x in baseline) for w in THRESHOLDS}
    OUTPUT.mkdir(parents=True, exist_ok=True)
    draw(caps, rows, f, psd, entries)
    report["fast_fft"] = fast_fft(caps, rows)
    with (OUTPUT/"events.csv").open("w", encoding="utf-8", newline="") as fp:
        writer = csv.DictWriter(fp, fieldnames=list(dict.fromkeys(k for r in rows for k in r)))
        writer.writeheader()
        writer.writerows(rows)
    (OUTPUT/"metrics.json").write_text(
        json.dumps(report, indent=2, ensure_ascii=False, allow_nan=False,
                   default=lambda x: x.tolist())+"\n", encoding="utf-8")
    if any(prior.digest(INPUT/p) != h for p, h in manifest.items()):
        raise RuntimeError("Capture set changed during analysis")
    print("Files verified:", len(manifest), "captures:", len(caps), "template:", len(shapes))
    print("One time-domain match per valid file (nominal, lowered only, guarded):",
          *(report[k] for k in ("passed", "unguarded_pass", "sensitive_pass")))
    print("FIR5, 12+ sweep calibration, repeated session:", models["FIR5_w50_12_40"]["repeat14"])
    print(OUTPUT)


if __name__ == "__main__":
    main()
