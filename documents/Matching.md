# Matching.cpp — 関数ドキュメント

**変数定義（共通）**

| 記号 | 意味 |
|------|------|
| $n$    | エージェント数 (`n_agent`) |
| $f$    | 企業数 (`n_firm`) |
| $C$    | 最大キャパシティ |
| $C_{total}$ | 全企業のキャパシティ総和 |
| k    | 企業とのマッチ数（または同僚数） |

---

## `Matching::Matching` （コンストラクタ）

```cpp
Matching(const std::vector<int>& agent_matchs, const std::vector<std::set<int>>& firm_matchs)
```

### 処理内容
エージェントのマッチ先企業と企業のマッチ済みエージェント集合を受け取り、
各エージェントの同僚集合 `agent_col_matchs` を構築する。

- 各エージェント `i` について、マッチ企業の `firm_matchs[firm]` を走査し、自分以外を同僚として登録。

### 計算量
| ステップ | 計算量 |
|----------|--------|
| 外側ループ（エージェント数） | O(n) |
| 内側ループ（企業のマッチ数） | O(C_j) per agent |
| `set::insert` | O(log C) per insertion |
| **合計** | **O(n · C · log C)** |

---

## `Matching::from_firm_assignment` （静的ファクトリ）

```cpp
static Matching from_firm_assignment(
    const std::vector<std::set<int>>& input_firm_match, const int& n_agents)
```

### 処理内容
企業→エージェント集合の割り当てから `Matching` オブジェクトを生成する。
各企業の `set<int>` を走査してエージェントのマッチ先企業 `agent_matchs` を構築し、コンストラクタを呼ぶ。

### 計算量
| ステップ | 計算量 |
|----------|--------|
| 全企業のエージェント走査 | O(C_total) |
| コンストラクタ呼び出し | O(n · C · log C) |
| **合計** | **O(n · C · log C)** |

---

## `Matching::compute_scores`

```cpp
void compute_scores(
    const std::vector<std::vector<int>>& agent_prefs,
    const std::vector<std::vector<int>>& firm_prefs,
    const std::vector<std::vector<int>>& agent_col_prefs)
```

### 処理内容
全エージェントと全企業のスコアを一括計算してキャッシュする。
2 回目以降の呼び出しは `scores_computed` フラグにより即時リターン（O(1)）。

- エージェントスコア: `compute_agent_score(matched_firm, colleagues, pref, col_pref)`
- 企業スコア: `compute_firm_score(matched_agents, pref)`

### 計算量
| ステップ | 計算量 |
|----------|--------|
| 全エージェントのスコア計算 | O(n · C) |
| 全企業のスコア計算 | O(f · C) |
| **合計（初回）** | **O((n + f) · C)** |
| **2回目以降** | **O(1)** |

---

## 個人合理性と3種類の安定性

`is_individually_rational(agent_prefs, firm_prefs, colleague_prefs)` は、成立する各マッチの双方が相手を受入可能か確認する。禁止同僚ペアも許さない。
企業の合計スコアによる相殺は認めない。受入可能性は正のスコア、未マッチ・空席は0で表す。

| 判定 | 逸脱ペアの列挙 | 定義 |
|---|---|---|
| `is_weakly_stable` | `weakly_blocking_pairs` | 空席への追加、満員時はすべての一人置換が実行可能 |
| `is_stable` | `blocking_pairs` | 空席への追加、満員時は最下位の在籍者との置換 |
| `is_strongly_stable` | `strongly_blocking_pairs` | 空席への追加、または在籍者一人との置換 |

各APIの引数は労働者選好、企業選好、同僚制約、企業定員の順。
3種類の判定APIは定員、共存制約、個人合理性を確認してから逸脱の有無を調べる。
逸脱列挙APIは `(worker, firm)` の0始まりの組を重複なく返す。
候補者は現在の所属より企業を厳密に好み、追加なら企業が候補者を空席より好み、
置換なら企業が候補者を置換対象より好むことを要求する。

弱安定の満員時は、候補者が最下位の在籍者より好ましく、全在籍者それぞれとの置換が実行可能であることを要求する。
強安定では空席があっても一人置換を認める。複数の在籍者を同時に外す逸脱は扱わない。
同僚評価は `0` / `-INF` の共存制約として扱い、両方向の拒否を確認する。
同僚ボーナスや企業の合計効用は安定性判定に使用しない。

最大定員を `C` とすると、安定性の逸脱列挙は安定で `O(n · f · C²)`、
弱安定・強安定で `O(n · f · C³)` の上界を持つ。全在籍者部分集合の指数的列挙は行わない。

詳しい定義と名称の移行は [修論版への整合](thesis_alignment.md) を参照。

---

## `Matching::print`

```cpp
void print() const
```

### 処理内容
マッチング情報（エージェントのマッチ先、企業のマッチ済みエージェント、同僚、スコア）を標準出力に表示する。

### 計算量
**O(n + f + C_total)** — 全エージェント・企業の情報を一度走査。

---

## `Matching::operator==`

```cpp
bool operator==(const Matching& other) const
```

### 処理内容
`agent_matchs` と `firm_matchs` が両方とも一致するか比較する。

### 計算量
| ステップ | 計算量 |
|----------|--------|
| `vector<int>` の比較 | O(n) |
| `vector<set<int>>` の比較 | O(f + C_total) |
| **合計** | **O(n + f + C_total)** |

---

## アクセッサ群

`get_agent_matchs`, `get_firm_matchs`, `get_agent_col_matchs`, `get_agent_scores`, `get_firm_scores`

### 処理内容
メンバ変数への const 参照を返す。スコア系はスコア未計算時に例外を投げる。

### 計算量
いずれも **O(1)**（参照返し）。
