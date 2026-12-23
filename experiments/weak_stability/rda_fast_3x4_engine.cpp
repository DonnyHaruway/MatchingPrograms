// Fast exhaustive thesis-RDA evaluator for ONE market: 3 firms, 4 workers,
// capacities (1,1,2). Same inputs, IDs and totals as rda_stability_engine driven
// by run_rda_stability_exhaustive.py; see rda_fast_3x4.md for the derivation.
//
// Usage: rda_fast_3x4_engine FORBIDDEN_PAIRS START_ID END_ID THREADS
// Writes one JSON object with the totals of [START_ID, END_ID) to stdout.
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <exception>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
using u8 = std::uint8_t;
using u64 = std::uint64_t;

constexpr int M = 4;                   // workers
constexpr int CONTEXTS = 24 * 24 * 24 * 12; // canonical worker-preference profiles
constexpr int FIRM_PROFILES = 120 * 120 * 5;
constexpr int MAX_SETS = 20;           // C(6,3)
constexpr int CLASSES = 1024;
constexpr u8 RATIONAL = 8;             // bit 3; bits 0,1,2 = weak, stable, strong
const int PAIRS[6][2] = {{0, 1}, {0, 2}, {0, 3}, {1, 2}, {1, 3}, {2, 3}};

// Orders list 0 (outside/vacancy) and one-based counterparts, best first.
std::vector<std::array<int, 4>> worker_orders, first_worker_orders;
std::vector<std::array<int, 5>> firm_orders;
std::array<std::array<int, 5>, 5> anchor_orders;
std::vector<int> forbidden_sets;       // bit p set = PAIRS[p] forbidden
int n_sets = 0;

// unit_verdict[order][incumbent or 0][workers wanting to move in]
u8 unit_verdict[120][5][16];
// pair_verdict[order][forbidden set][team mask][workers wanting to move in]
u8 pair_verdict[5][MAX_SETS][16][16];
// The same verdicts as four 16-bit counters, laid out for the innermost loop.
u64 pair_lanes[5][16][16][MAX_SETS];
u64 lane_mask[16];

struct Assignment {
    std::array<int, M> firm;           // 0 = unmatched, otherwise 1,2,3
    int code;                          // two bits per worker
    u8 member1, member2, team3;        // one-based incumbent / worker bit mask
};
std::vector<Assignment> assignments;

// An assignment seen under one worker-preference profile.
struct Candidate { u8 member1, member2, team3, want1, want2, want3; };

struct Totals {
    u64 processed = 0, evaluated = 0, nodes = 0, branches = 0, max_nodes = 0, max_deletions = 0;
    std::array<u64, 3> solutions{};
    std::array<u64, CLASSES> classes{}, first_id;
    // [initial conflicts][verdict][inputs, paths, distinct matchings]
    u64 leaves[2][8][3] = {}, returned[2][8][3] = {};
    Totals() { first_id.fill(~u64{0}); }

    void add(const Totals &o)
    {
        processed += o.processed; evaluated += o.evaluated;
        nodes += o.nodes; branches += o.branches;
        max_nodes = std::max(max_nodes, o.max_nodes);
        max_deletions = std::max(max_deletions, o.max_deletions);
        for (int d = 0; d < 3; ++d) solutions[d] += o.solutions[d];
        for (int c = 0; c < CLASSES; ++c) {
            classes[c] += o.classes[c];
            first_id[c] = std::min(first_id[c], o.first_id[c]);
        }
        for (int a = 0; a < 2; ++a) for (int v = 0; v < 8; ++v) for (int j = 0; j < 3; ++j) {
            leaves[a][v][j] += o.leaves[a][v][j];
            returned[a][v][j] += o.returned[a][v][j];
        }
    }
};

bool has_forbidden_pair(int set, int team)
{
    for (int p = 0; p < 6; ++p) {
        const int both = 1 << PAIRS[p][0] | 1 << PAIRS[p][1];
        if ((forbidden_sets[set] >> p & 1) && (team & both) == both) return true;
    }
    return false;
}

std::array<int, M> firm_scores(const std::array<int, 5> &order)
{
    std::array<int, M> scores{};
    const auto rank = [&](int label) { return int(std::find(order.begin(), order.end(), label) - order.begin()); };
    for (int w = 0; w < M; ++w) scores[w] = rank(0) - rank(w + 1);
    return scores;
}

// Capacity one: colleague constraints never matter, so all three definitions agree.
u8 judge_unit_firm(const std::array<int, M> &score, int incumbent, int want)
{
    if (incumbent && score[incumbent - 1] <= 0) return 0;
    const int threshold = incumbent ? score[incumbent - 1] : 0;
    for (int w = 0; w < M; ++w)
        if ((want >> w & 1) && score[w] > threshold) return RATIONAL;
    return RATIONAL | 7;
}

// Capacity two: mirrors find_blocking_pairs() in src/Matching.cpp.
u8 judge_pair_firm(const std::array<int, M> &score, int set, int team, int want)
{
    std::vector<int> members;
    for (int w = 0; w < M; ++w) if (team >> w & 1) members.push_back(w);
    if (members.size() > 2 || has_forbidden_pair(set, team)) return 0;
    for (int w : members) if (score[w] <= 0) return 0;
    bool weak_block = false, stable_block = false, strong_block = false;
    for (int w = 0; w < M; ++w) {
        if (!(want >> w & 1) || (team >> w & 1)) continue;
        const auto can_replace = [&](int removed) {
            return !has_forbidden_pair(set, (team & ~(1 << removed)) | 1 << w);
        };
        const bool vacancy = members.size() < 2;
        if (vacancy && score[w] > 0 && !has_forbidden_pair(set, team | 1 << w)) {
            weak_block = stable_block = strong_block = true;
            continue;
        }
        for (int incumbent : members)
            if (score[w] > score[incumbent] && can_replace(incumbent)) strong_block = true;
        if (!vacancy) {
            const int worst = *std::min_element(members.begin(), members.end(),
                [&](int a, int b) { return score[a] < score[b]; });
            if (score[w] > score[worst]) {
                if (can_replace(worst)) stable_block = true;
                if (std::all_of(members.begin(), members.end(), can_replace)) weak_block = true;
            }
        }
    }
    return RATIONAL | u8(!weak_block) | u8(!stable_block) << 1 | u8(!strong_block) << 2;
}

void build_tables(int forbidden_pairs)
{
    std::array<int, 4> w{0, 1, 2, 3};
    do {
        worker_orders.push_back(w);
        // Equal-capacity firms 1 and 2 are labeled in worker 1's order.
        if (std::find(w.begin(), w.end(), 1) < std::find(w.begin(), w.end(), 2)) first_worker_orders.push_back(w);
    } while (std::next_permutation(w.begin(), w.end()));
    std::array<int, 5> f{0, 1, 2, 3, 4};
    do firm_orders.push_back(f); while (std::next_permutation(f.begin(), f.end()));
    // Firm 3 ranks workers 1,2,3,4; only the vacancy position varies.
    for (int i = 0; i < 5; ++i)
        for (int j = 0, label = 0; j < 5; ++j) anchor_orders[i][j] = j == i ? 0 : ++label;

    // Lexicographic combinations, as itertools.combinations.
    std::vector<int> choice(forbidden_pairs);
    for (int i = 0; i < forbidden_pairs; ++i) choice[i] = i;
    while (true) {
        int set = 0;
        for (int p : choice) set |= 1 << p;
        forbidden_sets.push_back(set);
        int i = forbidden_pairs - 1;
        while (i >= 0 && choice[i] == 6 - forbidden_pairs + i) --i;
        if (i < 0) break;
        ++choice[i];
        for (int j = i + 1; j < forbidden_pairs; ++j) choice[j] = choice[j - 1] + 1;
    }
    n_sets = int(forbidden_sets.size());

    for (int bits = 0; bits < 16; ++bits)
        for (int d = 0; d < 4; ++d) if (bits >> d & 1) lane_mask[bits] |= u64{0xffff} << (16 * d);
    for (int o = 0; o < 120; ++o) {
        const auto score = firm_scores(firm_orders[o]);
        for (int t = 0; t < 5; ++t) for (int q = 0; q < 16; ++q) unit_verdict[o][t][q] = judge_unit_firm(score, t, q);
    }
    for (int o = 0; o < 5; ++o) {
        const auto score = firm_scores(anchor_orders[o]);
        for (int s = 0; s < n_sets; ++s) for (int t = 0; t < 16; ++t) for (int q = 0; q < 16; ++q) {
            const u8 verdict = judge_pair_firm(score, s, t, q);
            pair_verdict[o][s][t][q] = verdict;
            for (int d = 0; d < 4; ++d) if (verdict >> d & 1) pair_lanes[o][t][q][s] |= u64{1} << (16 * d);
        }
    }

    for (int code = 0; code < 256; ++code) {
        Assignment a{};
        a.code = code;
        int size[4] = {};
        for (int i = 0; i < M; ++i) {
            const int firm = a.firm[i] = code >> (2 * i) & 3;
            ++size[firm];
            if (firm == 1) a.member1 = u8(i + 1);
            if (firm == 2) a.member2 = u8(i + 1);
            if (firm == 3) a.team3 = u8(a.team3 | 1 << i);
        }
        if (size[1] <= 1 && size[2] <= 1 && size[3] <= 2) assignments.push_back(a);
    }
    if (assignments.size() != 115) throw std::logic_error("unexpected number of assignments");
}

// Everything that depends only on the workers' preferences.
struct WorkerContext {
    u8 rank[M][4];                     // rank[w][firm], 0 = unmatched; smaller is better
    Candidate by_code[256];
    std::array<Candidate, 115> acceptable;
    int n_acceptable = 0;

    explicit WorkerContext(u64 index)
    {
        const std::array<int, 4> *order[M];
        for (int w = M - 1; w > 0; --w) { order[w] = &worker_orders[index % 24]; index /= 24; }
        order[0] = &first_worker_orders[index];
        for (int w = 0; w < M; ++w) for (int j = 0; j < 4; ++j) rank[w][(*order[w])[j]] = u8(j);
        for (const auto &a : assignments) {
            Candidate c{a.member1, a.member2, a.team3, 0, 0, 0};
            bool rational = true;
            for (int w = 0; w < M; ++w) {
                const u8 current = rank[w][a.firm[w]];
                rational = rational && current <= rank[w][0];
                c.want1 |= u8((rank[w][1] < current) << w);
                c.want2 |= u8((rank[w][2] < current) << w);
                c.want3 |= u8((rank[w][3] < current) << w);
            }
            by_code[a.code] = c;
            if (rational) acceptable[n_acceptable++] = c;
        }
    }
};

// Zero-based acceptable workers, best first, terminated by -1.
using ProposalList = std::array<int, 5>;
ProposalList proposals(const std::array<int, 5> &order, int dropped = 0)
{
    ProposalList list;
    int n = 0;
    for (int j = 0; order[j]; ++j) if (!(dropped >> (order[j] - 1) & 1)) list[n++] = order[j] - 1;
    list[n] = -1;
    return list;
}

// Firm-proposing DA ignoring colleagues. Its result does not depend on proposal order.
int deferred_acceptance(const u8 (&rank)[M][4], const ProposalList &p1, const ProposalList &p2, const ProposalList &p3)
{
    const int *next[4] = {nullptr, p1.data(), p2.data(), p3.data()};
    int vacancies[4] = {0, 1, 1, 2}, firm_of[M] = {};
    while (true) {
        int firm = 1;
        while (firm < 4 && (!vacancies[firm] || *next[firm] < 0)) ++firm;
        if (firm == 4) break;
        const int worker = *next[firm]++;
        if (rank[worker][firm] < rank[worker][firm_of[worker]]) {
            ++vacancies[firm_of[worker]];
            firm_of[worker] = firm;
            --vacancies[firm];
        }
    }
    return firm_of[0] | firm_of[1] << 2 | firm_of[2] << 4 | firm_of[3] << 6;
}

struct PathList {
    std::array<int, 16> code;          // at most four nested binary deletions
    int size = 0;
    void push(int value)
    {
        if (size == int(code.size())) throw std::logic_error("RDA tree is deeper than expected");
        code[size++] = value;
    }
};

// Full RDA tree below one deletion history. Only firm 3 can hold a forbidden pair,
// and DA depends on the SET of dropped workers, so da(dropped) may be memoized.
template<class DA>
struct Search {
    DA &da;
    const u8 (&rank)[M][4];
    int set;
    PathList leaves;
    int nodes = 0, max_deletions = 0;

    PathList visit(int dropped, int deletions)
    {
        ++nodes;
        max_deletions = std::max(max_deletions, deletions);
        const int code = da(dropped);
        int team = 0;
        for (int w = 0; w < M; ++w) if ((code >> (2 * w) & 3) == 3) team |= 1 << w;
        PathList result;
        if (!has_forbidden_pair(set, team)) {
            leaves.push(code);
            result.push(code);
            return result;
        }
        int member[2], n = 0;
        for (int w = 0; w < M; ++w) if (team >> w & 1) member[n++] = w;
        for (int side = 0; side < 2; ++side) {
            const int removed = member[side], partner = member[1 - side];
            const auto child = visit(dropped | 1 << removed, deletions + 1);
            for (int i = 0; i < child.size; ++i) {
                const int destination = child.code[i] >> (2 * removed) & 3;
                const bool improved = rank[removed][destination] < rank[removed][3];
                const bool retained = (child.code[i] >> (2 * partner) & 3) == 3;
                if (improved || retained) result.push(child.code[i]);
            }
        }
        return result;
    }
};

struct PathSummary { int distinct = 0; std::array<int, 3> stable{}, distinct_stable{}; };

template<class Verdict>
PathSummary summarize(const PathList &paths, u64 (&pattern)[8][3], Verdict verdict)
{
    PathSummary result;
    int seen = 0;
    for (int i = 0; i < paths.size; ++i) {
        const int v = verdict(paths.code[i]);
        const bool first = std::find(paths.code.begin(), paths.code.begin() + i, paths.code[i])
            == paths.code.begin() + i;
        pattern[v][0] += !(seen >> v & 1);
        seen |= 1 << v;
        ++pattern[v][1];
        pattern[v][2] += first;
        result.distinct += first;
        for (int d = 0; d < 3; ++d) {
            result.stable[d] += v >> d & 1;
            result.distinct_stable[d] += first && (v >> d & 1);
        }
    }
    return result;
}

// Class index: conflict(1) | strong,stable,weak category (2 each) | exists (3).
// Categories follow the driver: none_stable, mixed, all_stable, empty.
void process_context(u64 index, u64 low, u64 high, Totals &t)
{
    const WorkerContext context(index);
    const u64 base = index * FIRM_PROFILES * n_sets, block = u64(5) * n_sets;
    std::array<Candidate, 115> after1;
    std::array<u8, 115> verdict1;
    struct Remaining { u8 team3, want3; u64 lanes; };
    std::array<Remaining, 115> after2;
    for (int o1 = 0; o1 < 120; ++o1) {
        const u64 base1 = base + o1 * 120 * block;
        if (base1 >= high || base1 + 120 * block <= low) continue;
        int n1 = 0;
        for (int i = 0; i < context.n_acceptable; ++i) {
            const auto &c = context.acceptable[i];
            const u8 v = unit_verdict[o1][c.member1][c.want1];
            if (v) { after1[n1] = c; verdict1[n1++] = v; }
        }
        const auto list1 = proposals(firm_orders[o1]);
        for (int o2 = 0; o2 < 120; ++o2) {
            const u64 base2 = base1 + o2 * block;
            if (base2 >= high || base2 + block <= low) continue;
            const bool partial = base2 < low || base2 + block > high;
            int n2 = 0;
            for (int i = 0; i < n1; ++i) {
                const u8 v = verdict1[i] & unit_verdict[o2][after1[i].member2][after1[i].want2];
                if (v) after2[n2++] = {after1[i].team3, after1[i].want3, lane_mask[v]};
            }
            const auto list2 = proposals(firm_orders[o2]);
            for (int o3 = 0; o3 < 5; ++o3) {
                // Number of rational / weak / stable / strong assignments per forbidden set.
                std::array<u64, MAX_SETS> counts{};
                for (int i = 0; i < n2; ++i) {
                    const u64 *lanes = pair_lanes[o3][after2[i].team3][after2[i].want3];
                    for (int s = 0; s < n_sets; ++s) counts[s] += lanes[s] & after2[i].lanes;
                }
                std::array<int, 16> memo;
                memo.fill(-1);
                auto da = [&](int dropped) {
                    if (memo[dropped] < 0) memo[dropped] = deferred_acceptance(
                        context.rank, list1, list2, proposals(anchor_orders[o3], dropped));
                    return memo[dropped];
                };
                const int initial = da(0);
                const auto &start = context.by_code[initial];
                const u8 units = unit_verdict[o1][start.member1][start.want1]
                    & unit_verdict[o2][start.member2][start.want2];
                for (int s = 0; s < n_sets; ++s) {
                    const u64 id = base2 + u64(o3) * n_sets + s;
                    if (partial && (id < low || id >= high)) continue;
                    std::array<int, 3> solutions;
                    int exists = 0;
                    for (int d = 0; d < 3; ++d) {
                        solutions[d] = int(counts[s] >> (16 * d) & 0xffff);
                        exists |= (solutions[d] > 0) << d;
                        t.solutions[d] += solutions[d];
                    }
                    ++t.processed;
                    t.evaluated += counts[s] >> 48;
                    int key = exists;
                    if (!has_forbidden_pair(s, start.team3)) {
                        // The first DA is the only node, leaf and return.
                        const int v = units & pair_verdict[o3][s][start.team3][start.want3] & 7;
                        if (!(v & 1) || (v & ~exists)) throw std::logic_error("invalid DA stability");
                        ++t.leaves[0][v][0];
                        for (int d = 0; d < 3; ++d) key |= (v >> d & 1 ? 2 : 0) << (3 + 2 * d);
                    } else {
                        Search<decltype(da)> search{da, context.rank, s, {}, 0, 0};
                        const auto returned = search.visit(0, 0);
                        const auto verdict = [&](int code) {
                            const auto &c = context.by_code[code];
                            return unit_verdict[o1][c.member1][c.want1] & unit_verdict[o2][c.member2][c.want2]
                                & pair_verdict[o3][s][c.team3][c.want3] & 7;
                        };
                        const auto raw = summarize(search.leaves, t.leaves[1], verdict);
                        const auto kept = summarize(returned, t.returned[1], verdict);
                        if (kept.stable[0] != returned.size) throw std::logic_error("RDA returned a matching that is not weakly stable");
                        for (int d = 0; d < 3; ++d) {
                            if (raw.distinct_stable[d] > solutions[d]) throw std::logic_error("RDA outputs exceed stable solutions");
                            const int category = !returned.size ? 3 : kept.stable[d] == returned.size ? 2 : kept.stable[d] ? 1 : 0;
                            key |= category << (3 + 2 * d);
                        }
                        key |= 512;
                        t.nodes += search.nodes;
                        t.branches += search.nodes - 1;
                        t.max_nodes = std::max<u64>(t.max_nodes, search.nodes);
                        t.max_deletions = std::max<u64>(t.max_deletions, search.max_deletions);
                    }
                    ++t.classes[key];
                    t.first_id[key] = std::min(t.first_id[key], id);
                }
            }
        }
    }
}

void print_patterns(const char *name, const u64 (&pattern)[2][8][3])
{
    std::cout << ",\"" << name << "\":{";
    bool first = true;
    for (int a = 0; a < 2; ++a) for (int v = 0; v < 8; ++v) {
        const auto &row = pattern[a][v];
        if (!row[0]) continue;
        std::cout << (first ? "" : ",") << '"' << a << ':' << v << "\":["
                  << row[0] << ',' << row[1] << ',' << row[2] << ']';
        first = false;
    }
    std::cout << '}';
}

void print_totals(Totals &t)
{
    // Conflict-free inputs were counted once; each has one node, leaf and return.
    u64 simple = 0;
    for (int v = 0; v < 8; ++v) {
        simple += t.leaves[0][v][0];
        for (int j = 0; j < 3; ++j) t.returned[0][v][j] = t.leaves[0][v][j] = t.leaves[0][v][0];
    }
    std::cout << "{\"processed\":" << t.processed << ",\"nodes\":" << t.nodes + simple
              << ",\"branches\":" << t.branches << ",\"max_nodes\":" << std::max<u64>(t.max_nodes, 1)
              << ",\"max_deletions\":" << t.max_deletions
              << ",\"assignment_candidates\":" << t.processed * assignments.size()
              << ",\"evaluated_assignments\":" << t.evaluated << ",\"stable_solution_counts\":["
              << t.solutions[0] << ',' << t.solutions[1] << ',' << t.solutions[2] << "],\"classes\":{";
    bool first = true;
    for (int c = 0; c < CLASSES; ++c) {
        if (!t.classes[c]) continue;
        std::cout << (first ? "" : ",") << '"' << (c >> 9) << ':' << (c & 1) << ':' << (c >> 1 & 1) << ':'
                  << (c >> 2 & 1) << ':' << (c >> 3 & 3) << ':' << (c >> 5 & 3) << ':' << (c >> 7 & 3)
                  << "\":[" << t.classes[c] << ',' << t.first_id[c] << ']';
        first = false;
    }
    std::cout << '}';
    print_patterns("patterns", t.leaves);
    print_patterns("returned_patterns", t.returned);
    std::cout << "}\n";
}
} // namespace

int main(int argc, char **argv)
{
    try {
        if (argc != 5) throw std::invalid_argument("usage: rda_fast_3x4_engine FORBIDDEN_PAIRS START_ID END_ID THREADS");
        const int forbidden = std::stoi(argv[1]), threads = std::stoi(argv[4]);
        const u64 low = std::stoull(argv[2]), high = std::stoull(argv[3]);
        if (forbidden < 1 || forbidden > 6 || threads < 1) throw std::invalid_argument("invalid arguments");
        build_tables(forbidden);
        const u64 context_size = u64(FIRM_PROFILES) * n_sets;
        if (low >= high || high > CONTEXTS * context_size) throw std::invalid_argument("input range outside the domain");

        Totals total;
        std::atomic<u64> next{low / context_size};
        std::mutex mutex;
        std::exception_ptr failure;
        std::vector<std::thread> pool;
        for (int i = 0; i < threads; ++i) pool.emplace_back([&] {
            try {
                Totals local;
                for (u64 c; (c = next++) * context_size < high;) process_context(c, low, high, local);
                const std::lock_guard<std::mutex> guard(mutex);
                total.add(local);
            } catch (...) {
                const std::lock_guard<std::mutex> guard(mutex);
                failure = std::current_exception();
            }
        });
        for (auto &thread : pool) thread.join();
        if (failure) std::rethrow_exception(failure);
        if (total.processed != high - low) throw std::logic_error("processed count does not cover the range");
        print_totals(total);
    } catch (const std::exception &error) {
        std::cerr << "Engine error: " << error.what() << '\n';
        return 1;
    }
}
