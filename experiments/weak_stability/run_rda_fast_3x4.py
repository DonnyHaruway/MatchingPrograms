#!/usr/bin/env python3
"""3社・4人（定員1,1,2）専用の高速なRDA全列挙と、現行版との照合。

  run      禁止ペア数ごとに全件を計算し、現行版と同じ形式で保存する
  compare  保存済みの2つの結果を比べる（再計算しない）
  verify   現行版の結果と同じ範囲を計算し直して比べる（分割実行の途中でもよい）
"""

import argparse
from datetime import datetime
import json
import math
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

import run_rda_stability_exhaustive as runner

HERE = Path(__file__).resolve().parent
BUILD = HERE.parents[1] / "build-release/experiments/weak_stability"
FAST_NAME, REFERENCE_NAME = "rda_fast_3x4_engine", "rda_stability_engine"
CAPACITIES = [1, 1, 2]
SEGMENTS = 100
# 実装や所要時間によって変わる項目。計算結果の比較には使わない。
TIMINGS = ("elapsed_seconds", "rda_seconds", "existence_seconds", "profiles_offset")


def fast_config(pairs, start, count, build):
    args = argparse.Namespace(firms=3, workers=4, capacities="1,1,2", forbidden_pairs=pairs,
                              start_id=start, count=count, write_profiles=False)
    domain, config = runner.new_config(args, runner.digest(build / FAST_NAME))
    config.update(implementation="fast_3x4", fast_driver_sha256=runner.digest(__file__),
                  example_engine_sha256=runner.digest(build / REFERENCE_NAME),
                  timing_note="elapsed_seconds is wall time; rda/existence_seconds are not measured")
    return domain, config


def merge_totals(total, part):
    if total is None:
        return part
    for key, value in part.items():
        if key in ("max_nodes", "max_deletions"):
            total[key] = max(total[key], value)
        elif key == "stable_solution_counts":
            total[key] = [a + b for a, b in zip(total[key], value)]
        elif key == "classes":
            for name, (count, first) in value.items():
                old = total[key].get(name, [0, first])
                total[key][name] = [old[0] + count, min(old[1], first)]
        elif isinstance(value, dict):
            for name, counts in value.items():
                old = total[key].get(name, [0, 0, 0])
                total[key][name] = [a + b for a, b in zip(old, counts)]
        else:
            total[key] += value
    return total


def make_state(domain, start, totals, build):
    """高速版の合計を、現行版のチェックポイントと同じ状態に変換する。"""
    state = runner.initial_state(start)
    state.update(processed=totals["processed"], next_id=start + totals["processed"],
                 classes={key: value[0] for key, value in totals["classes"].items()},
                 patterns=totals["patterns"], returned_patterns=totals["returned_patterns"],
                 max_nodes=totals["max_nodes"], max_deletions=totals["max_deletions"])
    column = lambda name, j: sum(row[j] for row in totals[name].values())
    state["stats"] = dict(
        nodes=totals["nodes"], branches=totals["branches"],
        leaves=column("patterns", 1), distinct_matchings=column("patterns", 2),
        assignment_candidates=totals["assignment_candidates"],
        evaluated_assignments=totals["evaluated_assignments"],
        returned_paths=column("returned_patterns", 1), returned_matchings=column("returned_patterns", 2))
    for d, summary in enumerate(state["summaries"]):
        for key, count in state["classes"].items():
            fields = list(map(int, key.split(":")))
            exists, category = fields[1 + d], fields[4 + d]
            summary["inputs"] += count
            summary["stable_exists" if exists else "stable_not_exists"] += count
            summary["rda_" + runner.CATEGORIES[category]] += count
            summary["exists_but_unreached"] += count if exists and category in (0, 3) else 0
        stable = lambda name, j: sum(row[j] for key, row in totals[name].items()
                                     if int(key.split(":")[1]) >> d & 1)
        summary["stable_leaves"] = stable("patterns", 1)
        summary["distinct_stable_matchings"] = stable("patterns", 2)
        summary["returned_stable_paths"] = stable("returned_patterns", 1)
        summary["distinct_returned_stable_matchings"] = stable("returned_patterns", 2)
        summary["stable_solution_counts"] = totals["stable_solution_counts"][d]
    # 具体例は現行版のエンジンで作り直す。分類が違えばここで検出できる。
    engine = runner.Engine(build / REFERENCE_NAME, domain)
    try:
        for key, (_, first) in totals["classes"].items():
            single = runner.initial_state(first)
            problem = domain.problem(first)
            runner.add_result(single, problem, engine.evaluate(problem))
            if list(single["classes"]) != [key]:
                raise RuntimeError(f"input {first}: fast class {key}, reference class {list(single['classes'])}")
            state["examples"].update(single["examples"])
    finally:
        engine.close()
    return state


def compute(pairs, start, count, jobs, build, segments=1, progress=None):
    domain, config = fast_config(pairs, start, count, build)
    end = config["end_id_exclusive"]
    began, totals = time.monotonic(), None
    size = max(1, math.ceil((end - start) / segments))
    for low in range(start, end, size):
        high = min(end, low + size)
        result = subprocess.run([str(build / FAST_NAME), str(pairs), str(low), str(high), str(jobs)],
                                stdout=subprocess.PIPE, text=True)
        if result.returncode:
            raise RuntimeError(f"fast engine failed for [{low}, {high})")
        totals = merge_totals(totals, json.loads(result.stdout))
        if progress:
            progress(high - start, end - start, time.monotonic() - began)
    state = make_state(domain, start, totals, build)
    state["elapsed_seconds"] = time.monotonic() - began
    return domain, config, state


def save(output, domain, config, state):
    """途中で止まった結果を完了と誤認しないよう、全ファイルを作ってから公開する。"""
    output.parent.mkdir(parents=True, exist_ok=True)
    temporary = Path(tempfile.mkdtemp(prefix=f".{output.name}-", dir=output.parent))
    runner.atomic_json(temporary / "config.json", config)
    runner.save_checkpoint(temporary, config, state, None)
    runner.atomic_json(temporary / "completion.json", dict(
        schema_version=runner.SCHEMA, complete=True,
        whole_domain_complete=config["start_id"] == 0 and state["next_id"] == domain.total,
        processed_representative_inputs=state["processed"],
        processed_labeled_inputs=state["processed"] * domain.weight,
        next_id=state["next_id"], elapsed_seconds=state["elapsed_seconds"],
        checkpoint_sha256=json.loads((temporary / "checkpoint.json").read_text())["sha256"]))
    temporary.chmod(0o755)
    temporary.rename(output)


def load(directory):
    """単独実行・統合結果・分割実行のルートのどれでも受け付ける。"""
    directory = Path(directory)
    if not (directory / "checkpoint.json").exists() and (directory / "merged/checkpoint.json").exists():
        directory = directory / "merged"
    config, state = runner.load_checkpoint(directory)
    return config, state


def differences(first, second):
    """範囲・市場と、時間以外のすべての集計・具体例を比べる。"""
    (config_a, state_a), (config_b, state_b) = first, second
    found = [f"config.{key}: {config_a.get(key)} != {config_b.get(key)}"
             for key in ("schema_version", "n_firms", "n_workers", "capacities", "forbidden_pairs", "start_id",
                         "enumeration", "rda_filter", "drop_rule", "strong_deviation")
             if config_a.get(key) != config_b.get(key)]
    for key in sorted(set(state_a) | set(state_b)):
        # JSONを通し、保存時の表現の違い（タプルとリスト）をなくす。
        a, b = (json.loads(runner.encode_json(state.get(key))) for state in (state_a, state_b))
        if key not in TIMINGS and a != b:
            text = f"{key}: {a} != {b}"
            found.append(text if len(text) < 600 else text[:600] + "...")
    return found


def run(args):
    for pairs in args.pairs:
        output = args.root.resolve() / f"{args.name}_k{pairs}"
        if (output / "completion.json").exists():
            print(f"k={pairs}: 完了済みのため飛ばします ({output})", flush=True)
            continue
        if output.exists():
            raise ValueError(f"output exists but is incomplete: {output}")
        def progress(done, total, elapsed):
            left = elapsed / done * (total - done)
            print(f"\rk={pairs}: {100 * done / total:5.1f}%  経過 {elapsed / 60:.1f}分  残り {left / 60:.1f}分 ",
                  end="", flush=True)
        domain, config, state = compute(pairs, 0, args.count, args.jobs, args.build, SEGMENTS, progress)
        save(output, domain, config, state)
        print(f"\rk={pairs}: 完了  {state['processed']:,}件  {state['elapsed_seconds'] / 60:.1f}分  {output}")
    return 0


def compare(args):
    first, second = load(args.first), load(args.second)
    found = differences(first, second)
    if found:
        print("不一致:\n  " + "\n  ".join(found))
        return 1
    config, state = first
    print(f"一致: k={config['forbidden_pairs']}  {state['processed']:,}件（全集計と具体例{len(state['examples'])}件）")
    return 0


def verify(args):
    root = args.reference
    chunks = [] if (root / "merged/checkpoint.json").exists() else sorted(
        path.parent for path in root.glob("chunks/part_*/completion.json"))
    targets = chunks or [root]
    if chunks and args.limit:
        # 選好に偏りがあるため、先頭だけでなく全体から等間隔に選ぶ。
        step = max(1, len(chunks) // args.limit)
        targets = chunks[::step][:args.limit]
    checked = failed = 0
    for number, target in enumerate(targets, 1):
        reference = load(target)
        config, state = reference
        if config["capacities"] != CAPACITIES or config["n_workers"] != 4:
            raise ValueError("verify supports only 3 firms, 4 workers, capacities 1,1,2")
        _, fast, result = compute(config["forbidden_pairs"], config["start_id"], state["processed"],
                                  args.jobs, args.build)
        found = differences((fast, result), reference)
        checked += state["processed"]
        if found:
            failed += 1
            print(f"\n不一致: {target}\n  " + "\n  ".join(found))
        print(f"\r{number}/{len(targets)}  {checked:,}件", end="", flush=True)
    print(f"\n{'一致' if not failed else f'不一致 {failed}か所'}: k={config['forbidden_pairs']}  {checked:,}件"
          f"  {datetime.now():%Y-%m-%d %H:%M}")
    return 1 if failed else 0


def pair_list(text):
    values = [int(part) for part in text.split(",")]
    if len(set(values)) != len(values) or any(not 1 <= k <= 6 for k in values):
        raise argparse.ArgumentTypeError("1〜6を重複なしのカンマ区切りで指定してください")
    return values


def positive(text):
    value = int(text)
    if value < 1:
        raise argparse.ArgumentTypeError("1以上を指定してください")
    return value


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    execute = commands.add_parser("run")
    execute.add_argument("--pairs", type=pair_list, default=[1, 2, 3, 4, 5, 6], help="既定 1,2,3,4,5,6")
    execute.add_argument("--root", type=Path, default=HERE / "outputs", help="出力先の親ディレクトリ")
    execute.add_argument("--name", default="fast_3x4", help="出力名の先頭部分")
    execute.add_argument("--count", type=positive, help="試行用: 先頭N件だけ計算")
    check = commands.add_parser("verify")
    check.add_argument("reference", type=Path, help="現行版の出力ディレクトリ")
    check.add_argument("--limit", type=positive, help="分割実行の途中なら、最大N区間だけ照合")
    for command in (execute, check):
        command.add_argument("--jobs", type=positive, default=os.cpu_count(), help="スレッド数（既定は全部）")
        command.add_argument("--build", type=Path, default=BUILD, help="実行ファイルのあるディレクトリ")
    both = commands.add_parser("compare")
    both.add_argument("first", type=Path)
    both.add_argument("second", type=Path)
    args = parser.parse_args(argv)
    if args.command != "compare":
        for name in (FAST_NAME, REFERENCE_NAME):
            if not (args.build / name).is_file():
                raise ValueError(f"{name} がありません。CMakeで {FAST_NAME} をビルドしてください: {args.build}")
    return dict(run=run, compare=compare, verify=verify)[args.command](args)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (ValueError, OSError, RuntimeError, KeyError) as error:
        print(f"Error: {error}", file=sys.stderr)
        sys.exit(1)
