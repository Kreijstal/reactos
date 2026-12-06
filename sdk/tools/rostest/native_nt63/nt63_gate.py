# SPDX-License-Identifier: GPL-2.0-or-later
"""Check native regressions against the native NT 6.3.9600 test baseline."""

from argparse import ArgumentParser
from collections import Counter
import csv
import json
from pathlib import Path
import re


WINDOWS_VERSION = "6.3.9600"
FAILURE_SITE = re.compile(
    r"(?P<site>[\w.+-]+\.(?:c|h|cc|cpp|cxx|inc|inl|s):\d+):[ \t]+"
    r"(?:Test failed:|Test succeeded inside todo block:)",
    re.IGNORECASE,
)


def load_results(path):
    results = {}
    with path.open(newline="", encoding="utf-8") as file:
        for row in csv.DictReader(file):
            key = row["module"] + ".exe", row["test"]
            if key in results:
                raise ValueError(f"{path}: duplicate result for {' '.join(key)}")
            results[key] = row
    return results


def passed(row):
    return (
        row["status"] == "ok"
        and row["rc"] == "0"
        and int(row["failures"]) == 0
        and int(row["executed"]) > 0
    )


def assert_nt63(path):
    raw = path.read_bytes()
    encoding = "utf-16" if raw.startswith((b"\xff\xfe", b"\xfe\xff")) else "utf-8-sig"
    for line in raw.decode(encoding).splitlines():
        columns = line.split()
        if len(columns) >= 2 and columns[0] == "9600" and columns[-1] == WINDOWS_VERSION:
            return
    raise ValueError(f"{path}: known failures require native Windows {WINDOWS_VERSION}")


def failure_details(logs, key, row):
    executable, test = key
    log = logs / f"{executable.removesuffix('.exe')}__{test}.log"
    content = log.read_text(encoding="latin-1")
    sites = Counter(FAILURE_SITE.findall(content))
    # ObType reports this explicit failure without Wine's usual prefix.
    if not sites and "kmt_test.h:554: Unknown build number: 9600" in content:
        sites["kmt_test.h:554"] = 1
    failures = int(row["failures"])
    return {
        "failures": failures,
        "unlocated": max(0, failures - sum(sites.values())),
        "sites": dict(sites),
    }


def within_baseline(actual, baseline):
    return (
        actual["failures"] <= baseline["failures"]
        and actual["unlocated"] <= baseline["unlocated"]
        and all(count <= baseline["sites"].get(site, 0)
                for site, count in actual["sites"].items())
    )


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("make", "check", "make-known", "check-known"))
    parser.add_argument("results", type=Path, help="CSV from the native test log summarizer")
    parser.add_argument("plan", type=Path, help="groups in run_box.sh plan format")
    parser.add_argument("--logs", type=Path, help="raw logs for matching failing assertions")
    parser.add_argument("--os-version", type=Path, help="WMIC OS version from this run")
    parser.add_argument("--known", type=Path, help="version-specific failure baseline JSON")
    options = parser.parse_args()
    results = load_results(options.results)
    known = {}
    if options.action.endswith("-known"):
        if not (options.logs and options.os_version and options.known):
            parser.error("--logs, --os-version and --known are required with known failures")
        assert_nt63(options.os_version)

    if options.action in ("make", "make-known"):
        wins = {key for key, row in results.items() if passed(row)}
        if not wins:
            parser.error("no passing groups with executed assertions")
        if options.action == "make-known":
            known = {" ".join(key): failure_details(options.logs, key, row)
                     for key, row in results.items() if row["status"] == "FAIL"}
            with options.known.open("x", encoding="utf-8") as file:
                json.dump({"windows_version": WINDOWS_VERSION, "groups": known},
                          file, indent=2, sort_keys=True)
                file.write("\n")
        groups = wins | {tuple(name.split()) for name in known}
        with options.plan.open("x", encoding="utf-8") as file:
            file.writelines(f"{executable} {test}\n" for executable, test in sorted(groups))
        print(f"Recorded {len(wins)} passing groups and {len(known)} known failing groups")
        return 0

    if options.action == "check-known":
        data = json.loads(options.known.read_text(encoding="utf-8"))
        if data["windows_version"] != WINDOWS_VERSION:
            parser.error("the baseline does not belong to this version of Windows")
        known = data["groups"]

    expected = []
    for line in options.plan.read_text(encoding="utf-8").splitlines():
        if line.strip() and not line.lstrip().startswith("#"):
            fields = line.split()
            if len(fields) != 2:
                parser.error(f"invalid plan entry: {line}")
            expected.append(tuple(fields))
    if not expected or len(set(expected)) != len(expected):
        parser.error("empty or duplicate gate entries")

    failed = 0
    matched_known = 0
    for key in expected:
        row = results.get(key)
        if row is not None and passed(row):
            continue
        name = " ".join(key)
        if row is not None and row["status"] == "FAIL" and name in known:
            actual = failure_details(options.logs, key, row)
            if within_baseline(actual, known[name]):
                matched_known += 1
                continue
            print(f"{name}: failure count or assertion sites exceed the NT 6.3 baseline")
        else:
            reason = "missing" if row is None else (
                f"{row['status']}, {row['executed']} executed, {row['failures']} failed"
            )
            print(f"{name}: {reason}")
        failed += 1
    print(f"{len(expected) - failed - matched_known} clean, "
          f"{matched_known} known failures, {failed} regressions")
    return int(failed != 0)


if __name__ == "__main__":
    raise SystemExit(main())
