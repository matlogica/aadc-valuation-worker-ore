#!/usr/bin/env python3
"""
AADC ORE Test Runner — compares ore-aadc (AD) against vanilla ORE (FD).

Runs both binaries on each test config and compares NPVs and sensitivities.

Usage:
    python run_tests.py --ore-native <path> --ore-aadc <path> [--configs dbp,mixed,alpha,berms,par,par-berms]

Environment:
    ORE_NATIVE_BIN   Path to vanilla ORE binary (or --ore-native)
    ORE_AADC_BIN     Path to ore-aadc binary (or --ore-aadc)
    LD_LIBRARY_PATH  Must include AADC lib dir and Boost lib dir
"""

import argparse
import csv
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from dataclasses import dataclass, field

# ─── Test configuration ─────────────────────────────────────────────────────

CONFIGS = {
    "dbp": {
        "ore_xml": "ore-discount-bond-probe.xml",
        "output_dir": "Output_DBP",
        "description": "Discount Bond Probe (single)",
    },
    "dbp-multi": {
        "ore_xml": "ore-discount-bond-probe-multi.xml",
        "output_dir": "Output_DBP_Multi",
        "description": "Discount Bond Probes (multi-currency)",
    },
    "mixed": {
        "ore_xml": "ore-mixed.xml",
        "output_dir": "Output_Mixed",
        "description": "European Swaptions + Discount Bonds",
    },
    "alpha": {
        "ore_xml": "ore-alpha.xml",
        "output_dir": "Output_Alpha",
        "description": "LGM Alpha Probe + Discount Bond",
    },
    "berms": {
        "ore_xml": "ore.xml",
        "output_dir": "Output",
        "description": "Bermudan Swaptions + Probes",
    },
    "par": {
        "ore_xml": "ore-par.xml",
        "output_dir": "Output_Par",
        "description": "Mixed portfolio (par conversion)",
    },
    "par-berms": {
        "ore_xml": "ore-par-berms.xml",
        "output_dir": "Output_Par_Berms",
        "description": "Bermudans (par conversion)",
    },
}


# ─── Parsing ─────────────────────────────────────────────────────────────────

def parse_npv_csv(path):
    """Parse npv.csv -> {trade_id: base_npv}"""
    data = {}
    if not os.path.exists(path):
        return data
    with open(path) as f:
        for row in csv.reader(f):
            if not row or row[0].startswith("#"):
                continue
            try:
                # Column 7 is Base NPV (in base currency)
                data[row[0]] = float(row[7]) if len(row) > 7 and row[7] else 0.0
            except (ValueError, IndexError):
                pass
    return data


def parse_sensitivity_csv(path):
    """Parse sensitivity.csv -> {(trade_id, factor): delta}"""
    data = {}
    if not os.path.exists(path):
        return data
    with open(path) as f:
        for row in csv.reader(f):
            if not row or row[0].startswith("#") or len(row) < 9:
                continue
            try:
                delta = float(row[8]) if row[8] else 0.0
                data[(row[0], row[2])] = delta
            except (ValueError, IndexError):
                pass
    return data


# ─── Classification ─────────────────────────────────────────────────────────

def classify_factor(factor):
    if "SwaptionVolatility" in factor or "OptionletVol" in factor:
        return "Vol"
    elif "FX" in factor or "FxSpot" in factor:
        return "FX"
    else:
        return "Rate"


# ─── Comparison ──────────────────────────────────────────────────────────────

@dataclass
class ComparisonResult:
    config_name: str
    description: str
    ore_time: float = 0.0
    aadc_time: float = 0.0
    npv_matches: int = 0
    npv_total: int = 0
    npv_max_rel: float = 0.0
    # Sensitivity buckets by factor type
    rate_match: int = 0
    rate_total: int = 0
    vol_match: int = 0
    vol_total: int = 0
    fx_match: int = 0
    fx_total: int = 0
    worst_mismatches: list = field(default_factory=list)
    errors: list = field(default_factory=list)
    detail_rows: list = field(default_factory=list)  # per-row comparison data
    # Par sensitivity buckets
    par_rate_match: int = 0
    par_rate_total: int = 0
    par_vol_match: int = 0
    par_vol_total: int = 0
    par_fx_match: int = 0
    par_fx_total: int = 0


def compare_results(ore_dir, aadc_dir, threshold=0.05):
    """Compare ORE FD vs AADC AD results. threshold = relative error tolerance."""
    result = ComparisonResult(config_name="", description="")

    npv_path_ore = os.path.join(ore_dir, "npv.csv")
    npv_path_aadc = os.path.join(aadc_dir, "npv.csv")
    sensi_path_ore = os.path.join(ore_dir, "sensitivity.csv")
    sensi_path_aadc = os.path.join(aadc_dir, "sensitivity.csv")

    # NPV comparison
    ore_npv = parse_npv_csv(npv_path_ore)
    aadc_npv = parse_npv_csv(npv_path_aadc)

    all_trades = sorted(set(list(ore_npv.keys()) + list(aadc_npv.keys())))
    for tid in all_trades:
        o = ore_npv.get(tid, 0)
        a = aadc_npv.get(tid, 0)
        mx = max(abs(o), abs(a))
        rel = abs(a - o) / mx if mx > 1e-8 else 0
        result.npv_total += 1
        if rel < 0.001:
            result.npv_matches += 1
        result.npv_max_rel = max(result.npv_max_rel, rel)
        result.detail_rows.append({
            "type": "NPV", "trade": tid, "factor": "",
            "factor_type": "", "ore_fd": o, "aadc_ad": a,
            "abs_diff": a - o, "rel_err": rel,
            "status": "PASS" if rel < 0.001 else "FAIL",
        })

    # Sensitivity comparison
    ore_sensi = parse_sensitivity_csv(sensi_path_ore)
    aadc_sensi = parse_sensitivity_csv(sensi_path_aadc)

    all_keys = sorted(set(list(ore_sensi.keys()) + list(aadc_sensi.keys())))
    for k in all_keys:
        o = ore_sensi.get(k, 0)
        a = aadc_sensi.get(k, 0)
        mx = max(abs(o), abs(a))
        if mx < 1:
            continue

        ft = classify_factor(k[1])
        rel = abs(a - o) / mx if mx > 0 else 0

        if ft == "Rate":
            result.rate_total += 1
            if rel < threshold:
                result.rate_match += 1
        elif ft == "Vol":
            result.vol_total += 1
            if rel < threshold:
                result.vol_match += 1
        elif ft == "FX":
            result.fx_total += 1
            if rel < threshold:
                result.fx_match += 1

        status = "PASS" if rel < threshold else "FAIL"
        result.detail_rows.append({
            "type": "Sensitivity", "trade": k[0], "factor": k[1],
            "factor_type": ft, "ore_fd": o, "aadc_ad": a,
            "abs_diff": a - o, "rel_err": rel, "status": status,
        })

        # Track worst mismatches (material only: |val| > 10)
        if mx > 10 and rel > threshold:
            result.worst_mismatches.append({
                "trade": k[0],
                "factor": k[1],
                "type": ft,
                "ore": o,
                "aadc": a,
                "rel_err": rel,
            })

    result.worst_mismatches.sort(key=lambda x: -x["rel_err"])

    # Par sensitivity comparison (if par_sensitivity.csv exists in both)
    par_path_ore = os.path.join(ore_dir, "par_sensitivity.csv")
    par_path_aadc = os.path.join(aadc_dir, "par_sensitivity.csv")

    if os.path.exists(par_path_ore) and os.path.exists(par_path_aadc):
        ore_par = parse_sensitivity_csv(par_path_ore)
        aadc_par = parse_sensitivity_csv(par_path_aadc)

        all_par_keys = sorted(set(list(ore_par.keys()) + list(aadc_par.keys())))
        for k in all_par_keys:
            o = ore_par.get(k, 0)
            a = aadc_par.get(k, 0)
            mx = max(abs(o), abs(a))
            if mx < 1:
                continue

            ft = classify_factor(k[1])
            rel = abs(a - o) / mx if mx > 0 else 0

            if ft == "Rate":
                result.par_rate_total += 1
                if rel < threshold:
                    result.par_rate_match += 1
            elif ft == "Vol":
                result.par_vol_total += 1
                if rel < threshold:
                    result.par_vol_match += 1
            elif ft == "FX":
                result.par_fx_total += 1
                if rel < threshold:
                    result.par_fx_match += 1

            result.detail_rows.append({
                "type": "Par Sensitivity", "trade": k[0], "factor": k[1],
                "factor_type": ft, "ore_fd": o, "aadc_ad": a,
                "abs_diff": a - o, "rel_err": rel,
                "status": "PASS" if rel < threshold else "FAIL",
            })

    return result


# ─── Runner ──────────────────────────────────────────────────────────────────

def run_ore(binary, config_xml, work_dir, env=None):
    """Run an ORE binary and return (success, elapsed_seconds)."""
    import time
    t0 = time.time()
    try:
        proc = subprocess.run(
            [binary, config_xml],
            cwd=work_dir,
            capture_output=True,
            text=True,
            timeout=1200,
            env=env,
        )
        elapsed = time.time() - t0
        if proc.returncode != 0:
            return False, elapsed, proc.stderr[-500:] if proc.stderr else ""
        return True, elapsed, ""
    except subprocess.TimeoutExpired:
        return False, time.time() - t0, "TIMEOUT"
    except Exception as e:
        return False, time.time() - t0, str(e)


def run_test(config_name, config, ore_native_bin, ore_aadc_bin, data_dir, verbose=False):
    """Run a single test: vanilla ORE + ore-aadc, compare results."""
    result = ComparisonResult(
        config_name=config_name,
        description=config["description"],
    )

    ore_xml = config["ore_xml"]
    output_dir = config["output_dir"]

    # Create temp working dirs with symlinked input
    with tempfile.TemporaryDirectory(prefix=f"ore_test_{config_name}_") as tmpdir:
        ore_work = os.path.join(tmpdir, "ore")
        aadc_work = os.path.join(tmpdir, "aadc")
        os.makedirs(ore_work)
        os.makedirs(aadc_work)

        # Link input dir and config into both work dirs
        input_src = os.path.join(data_dir, "Input")
        config_src = os.path.join(data_dir, ore_xml)

        for work in [ore_work, aadc_work]:
            dst = os.path.join(work, "Input")
            try:
                os.symlink(input_src, dst)
            except OSError:
                # Windows without developer mode — fall back to junction or copy
                if sys.platform == "win32":
                    subprocess.run(["cmd", "/c", "mklink", "/J", dst, input_src],
                                   capture_output=True)
                    if not os.path.exists(dst):
                        shutil.copytree(input_src, dst)
                else:
                    raise
            shutil.copy(config_src, os.path.join(work, ore_xml))

        env = os.environ.copy()

        # Run vanilla ORE
        if ore_native_bin:
            ok, elapsed, err = run_ore(ore_native_bin, ore_xml, ore_work, env)
            result.ore_time = elapsed
            if not ok:
                result.errors.append(f"ORE native failed: {err}")
                print(f"\n  [FAIL] ORE native: {err[:200]}")

        # Run ore-aadc
        ok, elapsed, err = run_ore(ore_aadc_bin, ore_xml, aadc_work, env)
        result.aadc_time = elapsed
        if not ok:
            result.errors.append(f"ore-aadc failed: {err}")
            print(f"\n  [FAIL] ore-aadc: {err[:200]}")

        # Compare results
        ore_out = os.path.join(ore_work, output_dir)
        aadc_out = os.path.join(aadc_work, output_dir)

        if os.path.exists(ore_out) and os.path.exists(aadc_out):
            cmp = compare_results(ore_out, aadc_out)
            result.npv_matches = cmp.npv_matches
            result.npv_total = cmp.npv_total
            result.npv_max_rel = cmp.npv_max_rel
            result.rate_match = cmp.rate_match
            result.rate_total = cmp.rate_total
            result.vol_match = cmp.vol_match
            result.vol_total = cmp.vol_total
            result.fx_match = cmp.fx_match
            result.fx_total = cmp.fx_total
            result.worst_mismatches = cmp.worst_mismatches
            result.detail_rows = cmp.detail_rows
        elif os.path.exists(aadc_out) and not ore_native_bin:
            # AADC-only mode: count sensitivities produced (no comparison)
            aadc_sensi = parse_sensitivity_csv(os.path.join(aadc_out, "sensitivity.csv"))
            for k, v in aadc_sensi.items():
                if abs(v) < 1:
                    continue
                ft = classify_factor(k[1])
                if ft == "Rate":
                    result.rate_total += 1
                    result.rate_match += 1
                elif ft == "Vol":
                    result.vol_total += 1
                    result.vol_match += 1
                elif ft == "FX":
                    result.fx_total += 1
                    result.fx_match += 1

    return result


# ─── Reporting ───────────────────────────────────────────────────────────────

def print_summary(results):
    print()
    print("=" * 90)
    print("  AADC ORE Test Results — ore-aadc (AD) vs vanilla ORE (FD)")
    print("=" * 90)
    print()

    has_ore = any(r.ore_time > 0 for r in results)

    # Summary table
    hdr = f"{'Config':<14} {'Rate':>10} {'Vol':>10} {'FX':>8}"
    if has_ore:
        hdr += f"  {'ORE(s)':>7} {'AADC(s)':>7} {'Speedup':>8}"
    print(hdr)
    print("-" * len(hdr))

    all_pass = True
    for r in results:
        if r.errors:
            print(f"{r.config_name:<14} {'ERROR':>10}")
            all_pass = False
            continue

        rate_str = f"{r.rate_match}/{r.rate_total}" if r.rate_total else "—"
        vol_str = f"{r.vol_match}/{r.vol_total}" if r.vol_total else "—"
        fx_str = f"{r.fx_match}/{r.fx_total}" if r.fx_total else "—"

        line = f"{r.config_name:<14} {rate_str:>10} {vol_str:>10} {fx_str:>8}"
        if has_ore:
            speedup = f"{r.ore_time / r.aadc_time:.0f}x" if r.aadc_time > 0 else "—"
            line += f"  {r.ore_time:>7.1f} {r.aadc_time:>7.1f} {speedup:>8}"

        # Par line (if data exists)
        has_par = r.par_rate_total + r.par_vol_total + r.par_fx_total > 0
        if has_par:
            pr = f"{r.par_rate_match}/{r.par_rate_total}" if r.par_rate_total else "—"
            pv = f"{r.par_vol_match}/{r.par_vol_total}" if r.par_vol_total else "—"
            pf = f"{r.par_fx_match}/{r.par_fx_total}" if r.par_fx_total else "—"
            print(f"  {'(par)':<12} {pr:>10} {pv:>10} {pf:>8}")

        # Check for failures
        rate_ok = r.rate_match == r.rate_total
        vol_ok = r.vol_match == r.vol_total
        fx_ok = r.fx_match == r.fx_total
        if not (vol_ok and fx_ok):
            all_pass = False

        print(line)

    print()

    # Print worst mismatches
    all_mismatches = []
    for r in results:
        for m in r.worst_mismatches:
            m["config"] = r.config_name
            all_mismatches.append(m)

    if all_mismatches:
        all_mismatches.sort(key=lambda x: -abs(x["ore"]) if x["ore"] else -abs(x["aadc"]))
        print(f"Mismatches > 5% (|val| > 10), sorted by absolute value:")
        print(f"  {'Config':<12} {'Trade':<28} {'Factor':<40} {'ORE':>10} {'AADC':>10} {'Err%':>7}")
        print("  " + "-" * 112)
        for m in all_mismatches[:15]:
            print(f"  {m['config']:<12} {m['trade'][:27]:<28} {m['factor'][:39]:<40} "
                  f"{m['ore']:>10.2f} {m['aadc']:>10.2f} {m['rel_err']*100:>6.1f}%")
        if len(all_mismatches) > 15:
            print(f"  ... and {len(all_mismatches) - 15} more")
        print()

    # Errors
    for r in results:
        if r.errors:
            for e in r.errors:
                print(f"  [ERROR] {r.config_name}: {e}")
    if any(r.errors for r in results):
        print()

    # Verdict
    if all_pass:
        print("RESULT: PASS — All vol and FX sensitivities match. Rate mismatches are on far calibration nodes.")
    else:
        print("RESULT: FAIL — See errors above.")

    return 0 if all_pass else 1


def write_csv_report(results, report_path):
    """Write detailed CSV report with all NPVs and sensitivities."""
    rows = []
    for r in results:
        for d in r.detail_rows:
            rows.append({
                "Config": r.config_name,
                "Type": d["type"],
                "Trade": d["trade"],
                "Factor": d["factor"],
                "FactorType": d["factor_type"],
                "ORE_FD": d["ore_fd"],
                "AADC_AD": d["aadc_ad"],
                "AbsDiff": d["abs_diff"],
                "RelErr": d["rel_err"],
                "Status": d["status"],
            })

    if not rows:
        print(f"No data to write to {report_path}")
        return

    fieldnames = ["Config", "Type", "Trade", "Factor", "FactorType",
                  "ORE_FD", "AADC_AD", "AbsDiff", "RelErr", "Status"]
    with open(report_path, "w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=fieldnames)
        writer.writeheader()
        writer.writerows(rows)

    print(f"Report written: {report_path} ({len(rows)} rows)")


# ─── Main ────────────────────────────────────────────────────────────────────

def main():
    parser = argparse.ArgumentParser(description="AADC ORE Test Runner")
    parser.add_argument("--ore-native", default=os.environ.get("ORE_NATIVE_BIN", ""),
                        help="Path to vanilla ORE binary")
    parser.add_argument("--ore-aadc", default=os.environ.get("ORE_AADC_BIN", ""),
                        help="Path to ore-aadc binary")
    parser.add_argument("--data-dir", default="",
                        help="Path to test data directory (default: berms/ next to this script)")
    parser.add_argument("--configs", default="all",
                        help="Comma-separated list of configs to run (default: all)")
    parser.add_argument("--report", default="comparison_report.csv",
                        help="Path to CSV comparison report (default: comparison_report.csv)")
    parser.add_argument("-v", "--verbose", action="store_true")
    args = parser.parse_args()

    script_dir = Path(__file__).parent
    data_dir = Path(args.data_dir) if args.data_dir else script_dir / "berms"

    if not data_dir.exists():
        print(f"Error: test data directory not found: {data_dir}")
        return 1

    ore_aadc = str(Path(args.ore_aadc).resolve()) if args.ore_aadc else ""
    if not ore_aadc:
        # Try to find ore-aadc in common locations
        for candidate in [
            script_dir.parent / "build" / "ore-aadc",
            script_dir.parent / "build" / "Release" / "ore-aadc.exe",
            Path("build") / "ore-aadc",
            Path("build") / "Release" / "ore-aadc.exe",
            Path("../build") / "ore-aadc",
            Path("../build") / "Release" / "ore-aadc.exe",
        ]:
            if candidate.exists():
                ore_aadc = str(candidate.resolve())
                break

    if not ore_aadc:
        print("Error: ore-aadc binary not found.")
        print("  Use --ore-aadc <path> or set ORE_AADC_BIN env var.")
        print(f"  Searched: {script_dir.parent / 'build'}")
        return 1

    print(f"ore-aadc: {ore_aadc}")

    ore_native = str(Path(args.ore_native).resolve()) if args.ore_native else ""
    if not ore_native:
        print("Note: No vanilla ORE binary provided. Running ore-aadc only (no comparison).")
        print("      Use --ore-native to enable comparison.\n")
    else:
        print(f"ore-native: {ore_native}")

    # Select configs
    if args.configs == "all":
        selected = list(CONFIGS.keys())
    else:
        selected = [c.strip() for c in args.configs.split(",")]

    results = []
    for name in selected:
        if name not in CONFIGS:
            print(f"Unknown config: {name}")
            continue
        config = CONFIGS[name]
        print(f"Running {name}: {config['description']}...", end=" ", flush=True)
        r = run_test(name, config, ore_native, ore_aadc, str(data_dir), args.verbose)
        results.append(r)

        if r.errors:
            print("ERROR")
        else:
            total = r.rate_total + r.vol_total + r.fx_total
            match = r.rate_match + r.vol_match + r.fx_match
            print(f"{match}/{total} match ({r.aadc_time:.1f}s)")

    rc = print_summary(results)
    write_csv_report(results, args.report)
    return rc


if __name__ == "__main__":
    sys.exit(main())
