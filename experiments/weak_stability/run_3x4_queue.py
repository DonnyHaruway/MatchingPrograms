#!/usr/bin/env python3
"""3社・4人（定員1,1,2）のRDA全列挙を、禁止ペア数ごとに順番に実行する。

  start   バックグラウンドで開始・再開（SSHを切断しても続く。完了分は飛ばす）
  status  進捗を表示（--watch で自動更新。Ctrl+Cで表示だけを終える）
  stop    途中経過を保存して停止

計算・再開・統合は manage_rda_exhaustive.py が行う。失敗したら次へ進まず止まる。
"""

import argparse
from datetime import datetime, timedelta
import fcntl
import json
import math
import os
from pathlib import Path
import signal
import subprocess
import sys
import time

HERE = Path(__file__).resolve().parent
MANAGER = HERE / "manage_rda_exhaustive.py"
BINARY = HERE.parents[1] / "build-release/experiments/weak_stability/run_rda_exhaustive"
MARKET = ["--firms", "3", "--workers", "4", "--capacities", "1,1,2"]
INPUTS_PER_PAIR_SET = 11_943_936_000
# 開始直後の残り時間に使う速度。2026-12のk=1の実測（71,663,616,000件 / 356,046秒）。
REFERENCE_RATE = 201_276
# 自分の速度がこの時間ぶん貯まったら、参考値から実測値に切り替える。
MEASURED_AFTER_SECONDS = 600
STATES = {"running": "実行中", "stopping": "停止処理中", "merging": "統合中", "complete": "完了",
          "stopped": "停止", "failed": "失敗", "chunks_complete": "統合待ち"}


def read_json(path):
    try:
        return json.loads(path.read_text())
    except FileNotFoundError:
        return None


def write_json(path, value):
    temporary = path.with_name(path.name + ".tmp")
    temporary.write_text(json.dumps(value, ensure_ascii=False, indent=2) + "\n")
    temporary.replace(path)


def is_complete(output):
    completion = read_json(output / "merged/completion.json")
    return bool(completion and completion.get("complete") is True)


class Queue:
    def __init__(self, root, name):
        self.root = root.resolve()
        self.name = name
        self.home = self.root / f"{name}_queue"
        self.settings = self.home / "queue.json"

    def output(self, pairs):
        return self.root / f"{self.name}_k{pairs}"

    def lock(self):
        """実行中のキューがなければロックを返す。あれば None。"""
        stream = (self.home / "queue.lock").open("a+")
        try:
            fcntl.flock(stream, fcntl.LOCK_EX | fcntl.LOCK_NB)
            return stream
        except BlockingIOError:
            stream.close()
            return None

    def is_running(self):
        if not (self.home / "queue.lock").exists():
            return False
        stream = self.lock()
        if stream is None:
            return True
        stream.close()
        return False


def start(queue, args):
    if not args.binary.is_file():
        raise SystemExit(f"実行ファイルがありません: {args.binary}\nREADME.mdの手順でビルドしてください。")
    queue.home.mkdir(parents=True, exist_ok=True)
    if queue.is_running():
        raise SystemExit("すでに実行中です。status で進捗を確認できます。")
    saved = read_json(queue.settings)
    requested = dict(pairs=args.pairs, count=args.count, chunk_size=args.chunk_size)
    if saved and any(saved[key] != value for key, value in requested.items()):
        raise SystemExit(f"前回と条件が違います（前回: {saved}）。\n"
                         "再開なら同じ条件で、別の実験なら --name を変えて実行してください。")
    write_json(queue.settings, dict(requested, jobs=args.jobs, binary=str(args.binary.resolve())))
    log_path = queue.home / "queue.log"
    with log_path.open("a") as log:
        process = subprocess.Popen(
            [sys.executable, str(Path(__file__).resolve()), "_run",
             "--root", str(queue.root), "--name", queue.name],
            stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
    # すぐ失敗する設定ミスを、開始できたと表示しないため少し待つ。
    time.sleep(3)
    if process.poll() not in (None, 0):
        raise SystemExit(f"開始に失敗しました。ログ: {log_path}")
    print(f"開始しました（SSHを切断しても続きます）。\nログ: {log_path}\n")
    show(queue)


def run(queue):
    """start が切り離して起動する本体。"""
    # status もロックを一瞬だけ取って確認するため、すぐには諦めない。
    for _ in range(20):
        lock = queue.lock()
        if lock is not None:
            break
        time.sleep(0.1)
    else:
        raise SystemExit("another queue is already running")
    settings = read_json(queue.settings)
    child, stopping = None, False

    def request_stop(signum, frame):
        nonlocal stopping
        stopping = True
        if child is not None and child.poll() is None:
            child.terminate()

    signal.signal(signal.SIGTERM, request_stop)
    signal.signal(signal.SIGINT, request_stop)
    signal.signal(signal.SIGHUP, signal.SIG_IGN)
    (queue.home / "queue.pid").write_text(f"{os.getpid()}\n")

    def log(message):
        print(f"[{datetime.now():%Y-%m-%d %H:%M:%S}] {message}", flush=True)

    for pairs in settings["pairs"]:
        output = queue.output(pairs)
        if is_complete(output):
            log(f"k={pairs}: already complete, skipped")
            continue
        if stopping:
            break
        command = [sys.executable, str(MANAGER), "run", "--output", str(output),
                   "--jobs", str(settings["jobs"]), "--status-every", "30"]
        if not output.exists():
            command += MARKET + ["--forbidden-pairs", str(pairs), "--binary", settings["binary"],
                                 "--chunk-size", str(settings["chunk_size"])]
            if settings["count"] is not None:
                command += ["--count", str(settings["count"])]
        log(f"k={pairs}: start")
        with (queue.home / f"k{pairs}.log").open("a") as stream:
            child = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=stream,
                                     stderr=subprocess.STDOUT)
            if stopping:  # 起動と停止要求が重なった場合
                child.terminate()
            code = child.wait()
        if stopping:
            break
        if code or not is_complete(output):
            log(f"k={pairs}: FAILED (exit {code}); see k{pairs}.log")
            return 1
        log(f"k={pairs}: complete")
    log("stopped by request" if stopping else "all complete")
    return 0


def stop(queue):
    if not queue.is_running():
        print("実行中ではありません。")
        return
    os.kill(int((queue.home / "queue.pid").read_text()), signal.SIGTERM)
    print("途中経過を保存して停止しています...", flush=True)
    deadline = time.monotonic() + 180
    while queue.is_running():
        if time.monotonic() > deadline:
            raise SystemExit("まだ停止していません。少し待ってから status で確認してください。")
        time.sleep(0.5)
    print("停止しました。同じ start で続きから再開できます。")


def duration(seconds):
    minutes = int(seconds // 60)
    days, minutes = divmod(minutes, 1440)
    hours, minutes = divmod(minutes, 60)
    return f"{days}日{hours:2d}時間" if days else f"{hours}時間{minutes:2d}分"


def report(queue):
    settings = read_json(queue.settings)
    if settings is None:
        return "まだ開始していません。"
    running = queue.is_running()
    rows, notes, wait, measured, current_seen, failed = [], [], 0.0, None, False, False
    for pairs in settings["pairs"]:
        output = queue.output(pairs)
        total = settings["count"] or INPUTS_PER_PAIR_SET * math.comb(6, pairs)
        saved = read_json(output / "manager_status.json") or {}
        done = saved.get("processed_representative_inputs", 0)
        elapsed = saved.get("manager_active_seconds", 0)
        if elapsed >= MEASURED_AFTER_SECONDS and done:
            measured = done / elapsed
        rate = measured or REFERENCE_RATE
        if is_complete(output):
            state, done = "完了", total
        elif not current_seen:
            current_seen = True
            name = saved.get("status")
            if running:
                state = STATES.get(name, "準備中") if name in ("running", "merging", "stopping") else "準備中"
                if name == "running":
                    age = time.time() - datetime.fromisoformat(saved["updated_at"]).timestamp()
                    if age > 180:
                        notes.append(f"注意: k={pairs}の進捗が{duration(age)}更新されていません。")
            elif name == "failed":
                state, failed = "失敗", True
                notes.append(f"k={pairs}が失敗しました: {saved.get('failed_chunks')}")
            else:
                state = "停止" if output.exists() else "未開始"
        else:
            state = "待ち"
        left = (total - done) / rate
        wait += left
        percent = 100 * done / total
        filled = int(percent / 5)
        finish = "-"
        if state == "完了":
            remaining = "-"
        else:
            remaining = duration(left)
            if running:
                finish = f"{datetime.now() + timedelta(seconds=wait):%m/%d %H:%M}"
        speed = f"{done / elapsed:,.0f}件/秒" if elapsed and done else "-"
        rows.append(f" k={pairs} [{'#' * filled}{'.' * (20 - filled)}] {percent:6.2f}%  {state}\n"
                    f"      {done:,} / {total:,}件  経過 {duration(elapsed)}  {speed}\n"
                    f"      残り {remaining}  終了予定 {finish}")
    everything = all(is_complete(queue.output(k)) for k in settings["pairs"])
    headline = "すべて完了" if everything else "実行中" if running else "失敗して停止" if failed else "停止中（start で再開）"
    lines = [f"3社4人 RDA全列挙: {headline}   {datetime.now():%Y-%m-%d %H:%M:%S}   {settings['jobs']}並列",
             "", *rows, ""]
    if not everything:
        lines.append(f"全体の残り: 約{duration(wait)}")
    if not running and not everything:
        notes.append(f"ログ: {queue.home}/queue.log と k*.log")
    return "\n".join(lines + notes)


def show(queue, watch=False):
    if not watch:
        print(report(queue))
        return
    try:
        while True:
            text = report(queue)
            print(f"\033[H\033[2J{text}\n\nCtrl+Cで表示を終了（計算は続きます）", flush=True)
            time.sleep(10)
    except KeyboardInterrupt:
        print()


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


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    for name in ("start", "status", "stop", "_run"):
        sub = commands.add_parser(name)
        sub.add_argument("--root", type=Path, default=HERE / "outputs", help="出力先の親ディレクトリ")
        sub.add_argument("--name", default="thesis_3x4", help="出力名の先頭部分")
        if name == "start":
            sub.add_argument("--pairs", type=pair_list, default=[2, 3, 4, 5, 6], help="実行順（既定 2,3,4,5,6）")
            sub.add_argument("--jobs", type=positive, default=32)
            sub.add_argument("--chunk-size", type=positive, default=100_000_000)
            sub.add_argument("--count", type=positive, help="試行用: 各kで先頭N件だけ実行")
            sub.add_argument("--binary", type=Path, default=BINARY)
        if name == "status":
            sub.add_argument("--watch", action="store_true", help="10秒ごとに更新")
    args = parser.parse_args()
    queue = Queue(args.root, args.name)
    if args.command == "start":
        start(queue, args)
    elif args.command == "status":
        show(queue, args.watch)
    elif args.command == "stop":
        stop(queue)
    else:
        return run(queue)
    return 0


if __name__ == "__main__":
    sys.exit(main())
