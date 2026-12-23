# 同僚制約のあるマッチングと修論版RDA

厳密な企業・労働者選好、未マッチ／空席、禁止同僚ペアを扱うC++17の実験コード。
修論版の全探索は、入力の対称性を除いた代表列挙、企業提案型RDAの全分岐探索、
各再帰での採否判定、全割当による3種類の安定解の存在・個数調査を一緒に行う。

- [定義と変更点](documents/thesis_alignment.md)
- [全探索CLIと出力形式](experiments/weak_stability/rda_three_stabilities.md)
- [サーバーでの分割・並列実行と再開・統合](experiments/weak_stability/rda_chunk_manager.md)

## 研究室サーバーでの実行

リポジトリ直下で実行する。実験のみのビルドにはGoogleTestの取得は不要。
Python 3.9以上、CMake、C++17コンパイラが必要。

```bash
git pull --ff-only
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build build-release --target run_rda_exhaustive -j8

# 件数だけ確認する。条件は実施したい市場に合わせる。
build-release/experiments/weak_stability/run_rda_exhaustive \
  --firms 3 --workers 4 --capacities 1,1,2 --forbidden-pairs 1 --dry-run

# 初回は短い試行で動作・速度を確認する。
python3 experiments/weak_stability/manage_rda_exhaustive.py run \
  --firms 3 --workers 4 --capacities 1,1,2 --forbidden-pairs 1 \
  --count 10000 --chunk-size 1000 --jobs 4 \
  --output experiments/weak_stability/outputs/thesis_smoke_3x4_k1

# 全件。長時間実行はtmux等の中で起動する。
python3 experiments/weak_stability/manage_rda_exhaustive.py run \
  --firms 3 --workers 4 --capacities 1,1,2 --forbidden-pairs 1 \
  --chunk-size 100000000 --jobs 32 \
  --output experiments/weak_stability/outputs/thesis_full_3x4_k1
```

中断後は、同じコード・ビルドで次を実行する。全区間完了後に自動統合する。

```bash
python3 experiments/weak_stability/manage_rda_exhaustive.py run \
  --output experiments/weak_stability/outputs/thesis_full_3x4_k1 --jobs 32
```

### 3社・4人の全列挙を高速に実行する

定員 `[1,1,2]` 専用。詳細は[高速版の説明](experiments/weak_stability/rda_fast_3x4.md)を参照。

```bash
cmake --build build-release --target rda_fast_3x4_engine -j8
python3 experiments/weak_stability/run_rda_fast_3x4.py run
```

### 3社・4人の禁止ペア数2〜6を順番に現行版で実行する

バックグラウンドで動くためtmuxは不要。停止・再起動・失敗の後は、同じ `start` で続きから再開する。

```bash
python3 experiments/weak_stability/run_3x4_queue.py start
python3 experiments/weak_stability/run_3x4_queue.py status --watch
python3 experiments/weak_stability/run_3x4_queue.py stop
```

出力は `experiments/weak_stability/outputs/thesis_3x4_k2` 〜 `_k6`。

並列数はサーバーの割当CPU数に合わせる。禁止ペア数ごとに出力先を分ける。
旧版の出力・チェックポイントは修論版へ継続せず、新しい出力先で再計算する。

## 検証

```bash
cmake -S . -B build-test -DCMAKE_BUILD_TYPE=Release
cmake --build build-test -j8
ctest --test-dir build-test -LE exhaustive --output-on-failure -j4
python3 tests/algorithms/test_rda_exhaustive_cli.py \
  "$PWD/build-test/experiments/weak_stability/run_rda_exhaustive"
```

初回のテスト構成はGoogleTestを取得する。保存済みなら
`-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=/absolute/path/to/googletest-src`
と `-DFETCHCONTENT_FULLY_DISCONNECTED=ON` を指定できる。
`exhaustive` ラベルの2テストは、旧研究用の大規模全探索であり、通常の検証とは別に実行する。
