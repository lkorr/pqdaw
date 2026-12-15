"""DF.3: statistics of Addictive Drums 2 fills, for the Drum Sequencer's fill generator.

Reads the AD2 MIDI exports in reference/inspiration/ad2_midi/ (git-ignored, XLN's licensed content: never committed)
and writes STATISTICS ONLY to tests/engine/fixtures/fill_stats.json -- aggregates per style family and fill length,
never the notes of a file. Prints a human-readable summary. Stdlib only; run with `python -I`:

    python -I tools/fixtures/drum_fill_stats.py [--corpus DIR] [--out FILE]

Corpus facts this relies on (checked by the script, see the summary):
  * format-0 SMF, ppq 960; the track-name meta is "<entry name> <variant>"; fills are the entries named "... Fill L-n ..".
  * A fill file is one bar of 4/4 (Hard Rock, Funk) or two bars of 3/4 / 6/8 (5760 ticks). Before the fill the hat
    foot keeps the pulse; L-n is the fill's length: n quarters in 4/4, n dotted quarters in 6/8; in 3/4 (two bars in
    the file) L-1 .. L-4 measure 2, 3, 4-5 and 6 quarters (`level_units_hist`: "level:units": count).
  * The landing (crash on the next 1) is NOT in the files: they end at the bar line (`lands_in_file` counts it).
  * AD2's default map (not GM): kick 36; snare 38, rimshot 39, 40/41 snare articulations, sidestick 37; toms high ->
    low 71, 69, 67, 65 (72/70/68/66: their rim hits); hat foot 48 (44); closed hats 42, 49-52; open hats 53-57 (46);
    ride 58-63; cymbals (crashes, chinas, splashes, chokes) 73-82. Everything else is reported as unclassified.
"""

import argparse
import collections
import json
import os
import statistics
import struct
import subprocess
import sys

PPQ = 960

KICK = {35, 36}
SNARE = {38, 39, 40, 41}
SIDESTICK = {37}
TOMS = {71: 0, 72: 0, 69: 1, 70: 1, 67: 2, 68: 2, 65: 3, 66: 3}  # index 0 = highest
HAT_FOOT = {44, 48}
HAT_CLOSED = {42, 49, 50, 51, 52}
HAT_OPEN = {46, 53, 54, 55, 56, 57}
RIDE = {58, 59, 60, 61, 62, 63}
CYMBAL = set(range(73, 83))


def voice_of(key):
    if key in KICK:
        return "K"
    if key in SNARE or key in SIDESTICK:
        return "S"
    if key in TOMS:
        return "T%d" % TOMS[key]
    if key in HAT_FOOT:
        return "F"
    if key in HAT_CLOSED or key in HAT_OPEN or key in RIDE:
        return "H"  # a time-keeping cymbal played by a hand
    if key in CYMBAL:
        return "C"
    return None


# ---- SMF ------------------------------------------------------------------------------------------------------------
def vlq(b, i):
    v = 0
    while True:
        c = b[i]
        i += 1
        v = (v << 7) | (c & 0x7F)
        if c < 0x80:
            return v, i


def parse_smf(path):
    b = open(path, "rb").read()
    if b[:4] != b"MThd":
        raise ValueError("not a MIDI file")
    _fmt, ntracks, ppq = struct.unpack(">HHH", b[8:14])
    i = 14
    name, notes, end = None, [], 0
    for _ in range(ntracks):
        if b[i:i + 4] != b"MTrk":
            raise ValueError("bad track")
        length = struct.unpack(">I", b[i + 4:i + 8])[0]
        j, stop, tick, status = i + 8, i + 8 + length, 0, 0
        while j < stop:
            d, j = vlq(b, j)
            tick += d
            st = b[j]
            if st == 0xFF:
                kind = b[j + 1]
                n, k = vlq(b, j + 2)
                data = b[k:k + n]
                j = k + n
                if kind == 0x03 and name is None:
                    name = data.decode("latin-1").strip()
                if kind == 0x2F:
                    end = max(end, tick)
            elif st in (0xF0, 0xF7):
                n, k = vlq(b, j + 1)
                j = k + n
            else:
                if st & 0x80:
                    status = st
                    j += 1
                hi = status & 0xF0
                if hi in (0xC0, 0xD0):
                    j += 1
                    continue
                a, v = b[j], b[j + 1]
                j += 2
                if hi == 0x90 and v > 0:
                    notes.append((tick * PPQ // ppq, a, v))
        i = stop
    notes.sort()
    return name or "", notes, end * PPQ // ppq


# ---- Families ---------------------------------------------------------------------------------------------------------
# (family key, the entry-name prefix, the feel family, metre, unit ticks, units in the file)
FAMILIES = [
    ("rock", "Hard Rock Fill", "straight", "4/4", 960, 4),
    ("funk", "Funk Fill", "straight", "4/4", 960, 4),
    ("34_straight", "3-4 Straight Fill", "straight", "3/4", None, None),
    ("34_swing", "3-4 Swing Fill", "swing", "3/4", None, None),
    ("68_straight", "6-8 Straight Fill", "straight", "6/8", 1440, 4),
    ("68_swing", "6-8 Swing Fill", "swing", "6/8", 1440, 4),
]

GRACE_TICKS = 100   # a hand note this close before another hand drum note is its grace note (flam / drag)
FLAM_TICKS = 60     # ... a single grace this close is a flam, else (or two of them) a drag
SAME_TICKS = 30     # notes this close are one onset
DIVISORS = [1, 2, 3, 4, 6, 8, 9, 12, 16, 18, 24]  # slots per unit a cell may use (coarsest that fits wins)


def fill_family(name):
    for fam in FAMILIES:
        if name.startswith(fam[1] + " L-"):
            level = int(name[len(fam[1]) + 3])
            return fam, level
    return None, None


def onsets_of(notes):
    """Notes -> onsets [(tick, [(voice, vel, key)])] with grace notes split off as (tick, kind)."""
    hand = [n for n in notes if voice_of(n[1]) in ("S", "T0", "T1", "T2", "T3")]
    graces = set()
    flams = drags = 0
    for idx, (t, k, v) in enumerate(hand):
        later = [h for h in hand[idx + 1:] if 0 < h[0] - t <= GRACE_TICKS]
        if later:
            graces.add((t, k, v))
    # grace chains: count flams / drags per main note
    mains_with_grace = collections.Counter()
    for (t, k, v) in graces:
        main = min((h for h in hand if 0 < h[0] - t <= GRACE_TICKS), key=lambda h: h[0])
        mains_with_grace[main[0]] += 1
    for main_t, count in mains_with_grace.items():
        nearest = min(main_t - g[0] for g in graces if 0 < main_t - g[0] <= GRACE_TICKS * count)
        if count == 1 and nearest <= FLAM_TICKS:
            flams += 1
        else:
            drags += 1
    rest = [n for n in notes if n not in graces]
    out = []
    for (t, k, v) in rest:
        voice = voice_of(k)
        if out and t - out[-1][0] <= SAME_TICKS:
            out[-1][1].append((voice, v, k))
        else:
            out.append([t, [(voice, v, k)]])
    return out, flams, drags, len(graces)


def cell_of(ticks_in_unit, unit):
    """Onset offsets inside one unit -> (slots, bitmask) on the coarsest grid that holds them all."""
    if not ticks_in_unit:
        return (1, 0)
    for d in DIVISORS:
        step = unit / d
        tol = min(40.0, 0.3 * step)
        mask, ok = 0, True
        for x in ticks_in_unit:
            slot = round(x / step)
            if abs(x - slot * step) > tol or slot >= d:
                ok = False
                break
            mask |= 1 << slot
        if ok:
            return (d, mask)
    return (0, 0)  # off every grid


def cell_name(cell):
    d, mask = cell
    if d == 0:
        return "off-grid"
    return "%d:%s" % (d, "".join("x" if mask >> s & 1 else "." for s in range(d)))


def direction(seq):
    """Tom indices in play order (0 = high) -> descending / ascending / static / mixed."""
    path = [x for i, x in enumerate(seq) if i == 0 or seq[i - 1] != x]
    if len(path) <= 1:
        return "static"
    down = sum(1 for a, b in zip(path, path[1:]) if b > a)
    up = sum(1 for a, b in zip(path, path[1:]) if b < a)
    if up == 0:
        return "descending"
    if down == 0:
        return "ascending"
    return "mostly_descending" if down >= 2 * up else "mixed"


def analyse_fill(notes, end, unit, units):
    bar_start = end - units * unit
    body = [n for n in notes if n[0] >= bar_start]
    nonfoot = [n for n in body if voice_of(n[1]) not in ("F", None)]
    if not nonfoot:
        return None
    first = nonfoot[0][0] - bar_start
    start_unit = int((first + 0.2 * unit) // unit)
    fill_units = units - start_unit
    t0 = bar_start + start_unit * unit
    span = [n for n in body if n[0] >= t0 - GRACE_TICKS]
    onsets, flams, drags, graces = onsets_of([n for n in span if voice_of(n[1]) != "F"])
    onsets = [o for o in onsets if o[0] >= t0 - SAME_TICKS]
    foot_in = sum(1 for n in span if voice_of(n[1]) == "F" and n[0] >= t0 - SAME_TICKS)
    if not onsets:
        return None
    hand_vel = [v for _, notes_ in onsets for (voice, v, _k) in notes_ if voice in ("S", "T0", "T1", "T2", "T3")]
    vmax = max(hand_vel) if hand_vel else 127
    r = {"units": fill_units, "onsets": len(onsets), "flams": flams, "drags": drags, "graces": graces,
         "foot_in": foot_in}
    # per onset: voices
    hand_seq, kick_alone, kick_total, accents, kick_under_acc, nonacc, kick_under_nonacc = [], 0, 0, 0, 0, 0, 0
    ghosts = hand_notes = 0
    unison = 0
    cymbal_in = 0
    kick_with_cymbal = 0
    acc_on_start = 0
    tom_seq = []
    vel_time = []
    for t, ns in onsets:
        voices = {voice for voice, _, _ in ns}
        hands = sorted(voice for voice in voices if voice in ("S", "T0", "T1", "T2", "T3"))
        has_kick = "K" in voices
        kick_total += has_kick
        if "C" in voices or "H" in voices:
            cymbal_in += 1
            kick_with_cymbal += has_kick
        if has_kick and not hands and not ("C" in voices or "H" in voices):
            kick_alone += 1
        if hands:
            hv = max(v for voice, v, _ in ns if voice in hands)
            vel_time.append((t, hv))
            hand_seq.append("+".join(hands))
            if len(hands) >= 2 or has_kick:
                unison += 1 if len(hands) >= 2 else 0
            for h in hands:
                if h.startswith("T"):
                    tom_seq.append(int(h[1]))
            for voice, v, _ in ns:
                if voice in hands:
                    hand_notes += 1
                    ghosts += v <= 0.45 * vmax
            if hv >= 0.8 * vmax:
                accents += 1
                into = (t - t0) / unit
                acc_on_start += abs(into - round(into)) * unit <= SAME_TICKS
                kick_under_acc += has_kick
            else:
                nonacc += 1
                kick_under_nonacc += has_kick
    r.update(hand_onsets=len(hand_seq), kick_onsets=kick_total, kick_alone=kick_alone, accents=accents,
             kick_under_accent=kick_under_acc, nonaccents=nonacc, kick_under_nonaccent=kick_under_nonacc,
             hand_notes=hand_notes, ghosts=ghosts, unison=unison, cymbal_onsets=cymbal_in,
             kick_with_cymbal=kick_with_cymbal, accents_on_unit_start=acc_on_start)
    changes = sum(1 for a, b in zip(hand_seq, hand_seq[1:]) if a != b)
    r["voice_changes"] = changes
    runs = []
    for i, x in enumerate(hand_seq):
        if i == 0 or hand_seq[i - 1] != x:
            runs.append(1)
        else:
            runs[-1] += 1
    r["runs"] = runs
    voices_used = {x for s in hand_seq for x in s.split("+")}
    r["toms"] = any(v.startswith("T") for v in voices_used)
    r["snare"] = "S" in voices_used
    r["distinct_toms"] = len({v for v in voices_used if v.startswith("T")})
    r["tom_direction"] = direction(tom_seq) if tom_seq else "none"
    # path class
    on = len(onsets)
    if kick_total >= 0.5 * on and kick_alone >= 0.3 * on:
        path = "kick_heavy"
    elif cymbal_in >= 2 and cymbal_in >= 0.25 * on:
        path = "cymbal_stabs"
    elif not r["toms"]:
        path = "linear_snare_kick" if kick_alone >= 0.25 * on else "snare_only"
    elif unison >= 0.3 * max(1, len(hand_seq)):
        path = "unison"
    elif not r["snare"]:
        path = "toms_" + r["tom_direction"]
    else:
        # snare <-> tom alternation (call and answer) vs snare then around the kit
        st = ["S" if s == "S" else "T" for s in hand_seq]
        blocks = [x for i, x in enumerate(st) if i == 0 or st[i - 1] != x]
        path = "call_answer" if len(blocks) >= 4 else "snare_then_toms" if blocks[0] == "S" else "toms_then_snare"
    r["path"] = path
    # dynamics
    if len(vel_time) >= 4:
        half = t0 + fill_units * unit / 2
        a = [v for t, v in vel_time if t < half]
        b = [v for t, v in vel_time if t >= half]
        if a and b:
            d = statistics.mean(b) - statistics.mean(a)
            r["contour"] = "crescendo" if d > 10 else "decrescendo" if d < -10 else "flat"
        else:
            r["contour"] = "flat"
    else:
        r["contour"] = "sparse"
    r["last_accented"] = bool(vel_time) and vel_time[-1][1] >= 0.8 * vmax
    r["vel_accent"] = sorted(v for _, v in vel_time if v >= 0.8 * vmax)
    r["vel_ghost"] = sorted(v for _, v in vel_time if v <= 0.45 * vmax)
    r["vel_max"] = vmax
    # cells per unit
    cells = []
    for u in range(fill_units):
        a = t0 + u * unit
        xs = [t - a for t, _ in onsets if a - SAME_TICKS <= t < a + unit - SAME_TICKS]
        cells.append(cell_of([max(0, x) for x in xs], unit))
    r["cells"] = cells
    counts = [bin(c[1]).count("1") for c in cells]
    if fill_units >= 2:
        if any(cells[i] == cells[i + 1] and counts[i] > 0 for i in range(fill_units - 1)):
            grammar = "repeat"
        elif counts[0] * 2 <= counts[-1] and counts[0] < counts[-1] and min(counts[:-1]) * 2 <= counts[-1]:
            grammar = "space_burst" if counts[0] <= 1 else "build"
        elif all(counts[i] <= counts[i + 1] for i in range(fill_units - 1)) and counts[-1] > counts[0]:
            grammar = "build"
        else:
            grammar = "varied"
    else:
        grammar = "single"
    r["grammar"] = grammar
    # ending: where the last onset sits in the last unit (in 1/12ths of the unit) and what it plays
    last_t, last_ns = onsets[-1]
    pos = (last_t - (end - unit)) / unit
    r["end_pos"] = round(pos * 12) / 12
    r["end_cymbal"] = any(voice in ("C",) for voice, _, _ in last_ns)
    r["lands_in_file"] = any(n[0] >= end - SAME_TICKS for n in notes)
    return r


def share(xs):
    return round(sum(1 for x in xs if x) / len(xs), 3) if xs else 0.0


def ratio(a, b):
    return round(a / b, 3) if b else 0.0


def hist(items, top=None):
    c = collections.Counter(items)
    n = sum(c.values())
    pairs = c.most_common(top)
    return {k: round(v / n, 3) for k, v in pairs} if n else {}


def summarise(fills):
    n = len(fills)
    units = sum(f["units"] for f in fills)
    out = {
        "count": n,
        "units_mean": round(units / n, 3),
        "onsets_per_unit": ratio(sum(f["onsets"] for f in fills), units),
        "hand_onsets_per_unit": ratio(sum(f["hand_onsets"] for f in fills), units),
        "kick_onsets_per_unit": ratio(sum(f["kick_onsets"] for f in fills), units),
        "kick_alone_share": ratio(sum(f["kick_alone"] for f in fills), sum(f["onsets"] for f in fills)),
        "voice_changes_mean": round(statistics.mean(f["voice_changes"] for f in fills), 3),
        "voice_changes_per_hand_onset": ratio(sum(f["voice_changes"] for f in fills),
                                              sum(max(0, f["hand_onsets"] - 1) for f in fills)),
        "run_length_hist": hist([min(r, 8) for f in fills for r in f["runs"]]),
        "share_with_toms": share([f["toms"] for f in fills]),
        "share_with_snare": share([f["snare"] for f in fills]),
        "distinct_toms_hist": hist([f["distinct_toms"] for f in fills]),
        "tom_direction": hist([f["tom_direction"] for f in fills if f["toms"]]),
        "paths": hist([f["path"] for f in fills]),
        "grammar": hist([f["grammar"] for f in fills]),
        "kick_under_accent": ratio(sum(f["kick_under_accent"] for f in fills), sum(f["accents"] for f in fills)),
        "kick_under_nonaccent": ratio(sum(f["kick_under_nonaccent"] for f in fills), sum(f["nonaccents"] for f in fills)),
        "kick_with_cymbal": ratio(sum(f["kick_with_cymbal"] for f in fills), sum(f["cymbal_onsets"] for f in fills)),
        "accents_on_unit_start": ratio(sum(f["accents_on_unit_start"] for f in fills), sum(f["accents"] for f in fills)),
        "accent_share": ratio(sum(f["accents"] for f in fills), sum(f["hand_onsets"] for f in fills)),
        "ghost_share": ratio(sum(f["ghosts"] for f in fills), sum(f["hand_notes"] for f in fills)),
        "unison_share": ratio(sum(f["unison"] for f in fills), sum(f["hand_onsets"] for f in fills)),
        "share_with_hat_foot": share([f["foot_in"] > 0 for f in fills]),
        "hat_foot_per_unit": ratio(sum(f["foot_in"] for f in fills), units),
        "share_with_flam": share([f["flams"] > 0 for f in fills]),
        "share_with_drag": share([f["drags"] > 0 for f in fills]),
        "share_with_cymbal": share([f["cymbal_onsets"] > 0 for f in fills]),
        "contour": hist([f["contour"] for f in fills]),
        "last_accented": share([f["last_accented"] for f in fills]),
        "end_pos_hist": hist([("%.3f" % f["end_pos"]) for f in fills], 6),
        "end_cymbal": share([f["end_cymbal"] for f in fills]),
        "lands_in_file": share([f["lands_in_file"] for f in fills]),
        "cells": hist([cell_name(c) for f in fills for c in f["cells"]], 24),
        "cell_grid": hist([c[0] for f in fills for c in f["cells"]]),
    }
    acc = [v for f in fills for v in f["vel_accent"]]
    gh = [v for f in fills for v in f["vel_ghost"]]
    out["vel_accent_median"] = statistics.median(acc) if acc else 0
    out["vel_ghost_median"] = statistics.median(gh) if gh else 0
    out["vel_max_median"] = statistics.median(f["vel_max"] for f in fills)
    return out


def default_corpus():
    here = os.path.dirname(os.path.abspath(__file__))
    root = os.path.dirname(os.path.dirname(here))
    cand = os.path.join(root, "reference", "inspiration", "ad2_midi")
    if os.path.isdir(cand):
        return cand
    try:  # a worktree: the corpus lives in the main checkout
        common = subprocess.run(["git", "-C", root, "rev-parse", "--git-common-dir"], capture_output=True, text=True,
                                check=True).stdout.strip()
        main = os.path.dirname(os.path.abspath(os.path.join(root, common)))
        return os.path.join(main, "reference", "inspiration", "ad2_midi")
    except (OSError, subprocess.CalledProcessError):
        return cand


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--corpus", default=None)
    ap.add_argument("--out", default=os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(
        os.path.abspath(__file__)))), "tests", "engine", "fixtures", "fill_stats.json"))
    args = ap.parse_args()
    corpus = args.corpus or default_corpus()
    files = sorted(f for f in os.listdir(corpus) if f.lower().endswith(".mid"))
    if not files:
        sys.exit("no .mid files in " + corpus)
    unclassified = collections.Counter()
    fills = collections.defaultdict(list)
    starts = collections.defaultdict(collections.Counter)
    skipped = 0
    beats_vel = collections.defaultdict(lambda: collections.defaultdict(list))
    for f in files:
        name, notes, end = parse_smf(os.path.join(corpus, f))
        for _, k, _ in notes:
            if voice_of(k) is None:
                unclassified[k] += 1
        fam, level = fill_family(name)
        if fam is None:
            # beats: what the fills sit against (velocities by voice; ghost snare share)
            for prefix in FAMILIES:
                stem = prefix[1].replace(" Fill", "")
                if name.startswith(stem + " Beat") or (stem == "Funk" and name.startswith("Funky Groove")):
                    for _, k, v in notes:
                        beats_vel[prefix[0]][voice_of(k) or "?"].append(v)
            continue
        key, _prefix, _feel, metre, unit, units = fam
        if unit is None:  # 3/4: two bars of 3/4 in the file; the unit is measured below from the starts
            unit, units = 960, end // 960
        r = analyse_fill(notes, end, unit, units)
        if r is None:
            skipped += 1
            continue
        starts[key][(level, r["units"])] += 1
        fills[(key, level)].append(r)
        fills[(key, "all")].append(r)
    out = {
        "about": "DF.3: aggregate statistics of Addictive Drums 2 fills (tools/fixtures/drum_fill_stats.py). "
                 "Statistics only -- no notes of any file. Units: quarters (4/4, 3/4), dotted quarters (6/8).",
        "files": len(files),
        "fills": sum(len(v) for (k, lv), v in fills.items() if lv == "all"),
        "skipped": skipped,
        "unclassified_notes": {str(k): v for k, v in sorted(unclassified.items())},
        "families": {},
    }
    for key, _prefix, feel, metre, unit, units in FAMILIES:
        if (key, "all") not in fills:
            continue
        fam = {"feel": feel, "metre": metre, "unit_ticks": unit or 960,
               "level_units": {str(lv): u for (lv, u), _ in sorted(starts[key].items())},
               "level_units_hist": {"%d:%d" % lu: c for lu, c in sorted(starts[key].items())},
               "all": summarise(fills[(key, "all")]), "levels": {}}
        for lv in range(1, 5):
            if (key, lv) in fills:
                fam["levels"][str(lv)] = summarise(fills[(key, lv)])
        bv = beats_vel.get(key)
        if bv:
            fam["beats"] = {v: {"median_vel": statistics.median(xs), "n": len(xs)} for v, xs in sorted(bv.items())
                            if len(xs) >= 20}
        out["families"][key] = fam
    os.makedirs(os.path.dirname(args.out), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as fh:
        json.dump(out, fh, indent=1, sort_keys=False)
        fh.write("\n")
    # ---- summary -----------------------------------------------------------------------------------------------------
    print("corpus %s: %d files, %d fills (%d skipped)" % (corpus, len(files), out["fills"], skipped))
    print("unclassified notes:", out["unclassified_notes"])
    for key, fam in out["families"].items():
        a = fam["all"]
        print("\n== %s (%s, %s) n=%d  level:units %s" % (key, fam["feel"], fam["metre"], a["count"],
                                                         fam["level_units_hist"]))
        for lv, s in [("all", a)] + sorted(fam["levels"].items()):
            print("  L%s n=%3d on/u %.2f hand/u %.2f kick/u %.2f kAlone %.2f vch/hand %.2f toms %.2f kAcc %.2f "
                  "kNon %.2f acc %.2f ghost %.2f uni %.2f foot %.2f flam %.2f drag %.2f cym %.2f lastAcc %.2f" % (
                      lv, s["count"], s["onsets_per_unit"], s["hand_onsets_per_unit"], s["kick_onsets_per_unit"],
                      s["kick_alone_share"], s["voice_changes_per_hand_onset"], s["share_with_toms"],
                      s["kick_under_accent"], s["kick_under_nonaccent"], s["accent_share"], s["ghost_share"],
                      s["unison_share"], s["share_with_hat_foot"], s["share_with_flam"], s["share_with_drag"],
                      s["share_with_cymbal"], s["last_accented"]))
        print("  kick with cymbal %.2f  accents on unit start %.2f" % (a["kick_with_cymbal"], a["accents_on_unit_start"]))
        print("  paths", a["paths"])
        print("  toms dir", a["tom_direction"], " distinct toms", a["distinct_toms_hist"])
        print("  grammar", a["grammar"], " contour", a["contour"])
        print("  runs", a["run_length_hist"])
        print("  end pos", a["end_pos_hist"], " end cymbal", a["end_cymbal"], " lands in file", a["lands_in_file"])
        print("  grid", a["cell_grid"])
        print("  cells", dict(list(a["cells"].items())[:14]))
        print("  vel accent/ghost/max median", a["vel_accent_median"], a["vel_ghost_median"], a["vel_max_median"])


if __name__ == "__main__":
    main()
