# 3社・4人専用の高速なRDA全列挙

`run_rda_fast_3x4.py`は、企業3・個人4・定員`[1,1,2]`に限り、
[現行の3安定性CLI](rda_three_stabilities.md)と同じ入力・同じ集計を高速に計算する。
定義・入力ID・出力形式は変えていない。他の市場には使えない。

## 実行

```bash
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build build-release --target rda_fast_3x4_engine -j8

# 禁止ペア数1〜6を順番に全件計算する。
python3 experiments/weak_stability/run_rda_fast_3x4.py run
```

出力は `experiments/weak_stability/outputs/fast_3x4_k1` 〜 `_k6`。
完了済みのペア数は飛ばす。1つのペア数の途中で止めた場合、そのペア数は最初から計算する。
`--pairs 2,3` で対象、`--jobs 12` でスレッド数を指定する。

## 現行版との照合

```bash
# 保存済みの2つの結果を比べる。
python3 experiments/weak_stability/run_rda_fast_3x4.py compare \
  experiments/weak_stability/outputs/fast_3x4_k1 \
  experiments/weak_stability/outputs/thesis_3x4_k1_20261209

# 分割実行の途中でも、完了した区間を計算し直して比べる。
python3 experiments/weak_stability/run_rda_fast_3x4.py verify \
  experiments/weak_stability/outputs/thesis_3x4_k2
```

所要時間以外のすべての集計と、分類ごとの具体例（入力ID・経路・証拠）を比べる。
照合で確かめられるのは現行版と同じ結果になることで、定義の解釈の正しさではない。

## 速くなる理由

調べる入力と答えは同じで、入力間で重複する計算を省く。近似や標本抽出はしない。

- **企業ごとの判定を表にする。** ブロッキングの判定で他の企業に依存するのは
  「その企業へ移りたい個人の集合」だけである。企業の選好・在籍者・希望者の集合・
  禁止ペア集合の全組合せを先に判定し、割当の判定は3社分の表の論理積とする。
- **割当の候補を段階的に絞る。** 個人の選好だけで決まる条件は、その選好を共有する
  全入力で1回だけ調べる。途中で外すのは個人合理性を満たさない割当だけである。
- **DAを使い回す。** DAは同僚の制約に依存しないため、禁止ペア集合の間で共有する。
  RDAの分岐内では、削除した個人の集合が同じなら同じDAの結果を使う。
- **列挙・集計をC++内で行う。** 具体例だけは現行の `rda_stability_engine` で作り直し、
  分類が高速版と一致しなければエラーにする。

RDAの全分岐と、各再帰での採否判定は現行版と同じ順序・条件でたどる。

## 出力の違い

`rda_seconds`・`existence_seconds`は分けて測れないため0とする。
`elapsed_seconds`は実際の経過時間。`config.json`に `implementation: fast_3x4` と記録する。
