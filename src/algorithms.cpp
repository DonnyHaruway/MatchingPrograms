#include "algorithms.hpp"
#include "CommonTypes.hpp"
#include <iostream>
#include <iterator>
#include <tuple>
#include <stdexcept>

using namespace MatchingTypes;

namespace {
enum class DARemovalPolicy { random, history_priority, firm_preference };

std::vector<DAConflict> find_colleague_conflicts(
    const std::vector<std::set<int>> &firm_match,
    const std::vector<std::vector<int>> &agent_col_prefs
)
{
    std::vector<DAConflict> conflicts;
    for (int firm = 0; firm < static_cast<int>(firm_match.size()); ++firm) {
        const auto &agents = firm_match[firm];
        for (auto left = agents.begin(); left != agents.end(); ++left) {
            for (auto right = std::next(left); right != agents.end(); ++right) {
                if (agent_col_prefs[*left][*right] == -INF
                    || agent_col_prefs[*right][*left] == -INF) {
                    conflicts.push_back({firm, *left, *right});
                }
            }
        }
    }
    return conflicts;
}

std::size_t record_search_node(
    DASearchTree &tree, Matching matching, const std::vector<DAConflict> &conflicts,
    const std::vector<DADeletion> &deletions,
    const std::vector<int> &capacities,
    const std::vector<std::vector<int>> &agents,
    const std::vector<std::vector<int>> &original_firms,
    const std::vector<std::vector<int>> &current_firms,
    const std::vector<std::vector<int>> &colleagues
)
{
    const auto id = tree.nodes.size();
    const bool original_stable = matching.is_weakly_stable(
        agents, original_firms, colleagues, capacities);
    const bool reduced_stable = matching.is_weakly_stable(
        agents, current_firms, colleagues, capacities);
    auto blockers = matching.weakly_blocking_pairs(
        agents, original_firms, colleagues, capacities);
    tree.nodes.push_back({std::move(matching), conflicts, deletions,
                          original_stable, reduced_stable, std::move(blockers), {}});
    if (conflicts.empty()) tree.leaves.push_back(id);
    return id;
}

DASearchTree recursive_DA(
    const int &n_agents, const int &n_firms,
    const std::vector<int> &capacities,
    const std::vector<std::vector<int>> &agents,
    const std::vector<std::vector<int>> &firms,
    const std::vector<std::vector<int>> &colleagues,
    decltype(&doctor_proposing_DA_algorithm) run_DA
)
{
    DASearchTree tree;
    auto current_firms = firms;
    std::vector<DADeletion> deletions;
    std::function<std::size_t()> visit = [&]() {
        auto matching = run_DA(n_agents, n_firms, capacities, agents, current_firms);
        const auto conflicts = find_colleague_conflicts(matching.get_firm_matchs(), colleagues);
        const auto node = record_search_node(tree, std::move(matching), conflicts, deletions,
                                             capacities, agents, firms, current_firms, colleagues);
        if (conflicts.empty()) tree.nodes[node].returned_leaves.push_back(node);
        for (std::size_t pair = 0; pair < conflicts.size(); ++pair) {
            const auto conflict = conflicts[pair];
            for (int removed : {conflict.left, conflict.right}) {
                const auto branch = tree.branches.size();
                tree.branches.push_back({node, std::nullopt, pair, removed, {}, {}});
                const auto previous = current_firms[conflict.firm];
                // Drop places this worker immediately below the outside option,
                // preserving every other worker's relative order (outside score 0).
                for (auto &score : current_firms[conflict.firm])
                    if (score < 0 && score > -INF) --score;
                current_firms[conflict.firm][removed] = -1;
                deletions.push_back({conflict.firm, removed});
                const auto child = visit();
                tree.branches[branch].to = child;
                const int partner = removed == conflict.left ? conflict.right : conflict.left;
                // Filter the child's RETURN set, not its DA output or raw leaves.
                for (auto leaf : tree.nodes[child].returned_leaves) {
                    const auto &assignment = tree.nodes[leaf].matching.get_agent_matchs();
                    const int destination = assignment[removed];
                    const bool improved = (destination == UNMATCHED ? 0 : agents[removed][destination])
                        > agents[removed][conflict.firm];
                    if (improved || assignment[partner] == conflict.firm) {
                        tree.nodes[node].returned_leaves.push_back(leaf);
                        tree.branches[branch].accepted_leaves.push_back(leaf);
                    } else tree.branches[branch].rejected_leaves.push_back(leaf);
                }
                deletions.pop_back();
                current_firms[conflict.firm] = previous;
            }
        }
        return node;
    };
    visit();
    tree.returned_leaves = tree.nodes[0].returned_leaves;
    std::set<std::vector<int>> distinct;
    for (auto leaf : tree.returned_leaves)
        if (distinct.insert(tree.nodes[leaf].matching.get_agent_matchs()).second)
            tree.outputs.push_back(leaf);
    return tree;
}

Matching iterated_DA(
    const int &n_agents,
    const int &n_firms,
    const std::vector<int> &firm_capacities,
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs,
    const std::vector<std::vector<int>> &agent_col_prefs,
    std::optional<unsigned int> seed,
    const DARandomChoiceSelector &choice_selector,
    decltype(&doctor_proposing_DA_algorithm) run_DA,
    DARemovalPolicy removal_policy = DARemovalPolicy::random,
    DASearchTree *trace = nullptr
)
{
    std::mt19937 rng(seed.has_value() ? *seed : std::random_device{}());
    auto current_firm_prefs = firm_prefs;
    // Zero means this worker has never been retained when resolving a pair at this firm.
    std::vector<std::vector<int>> first_retained_iteration;
    if (removal_policy == DARemovalPolicy::history_priority) {
        first_retained_iteration.assign(n_firms, std::vector<int>(n_agents, 0));
    }
    std::uniform_int_distribution<int> choose_endpoint(0, 1);
    int iteration = 0;
    std::vector<DADeletion> deletions;
    std::optional<std::size_t> pending_branch;

    while (true) {
        // A: Run a complete fresh DA, ignoring colleague preferences.
        auto matching = run_DA(n_agents, n_firms, firm_capacities, agent_prefs, current_firm_prefs);
        const auto conflicts = find_colleague_conflicts(matching.get_firm_matchs(), agent_col_prefs);
        std::size_t node = 0;
        if (trace) {
            node = record_search_node(*trace, matching, conflicts, deletions, firm_capacities,
                                     agent_prefs, firm_prefs, current_firm_prefs, agent_col_prefs);
            if (pending_branch) trace->branches[*pending_branch].to = node;
        }
        if (conflicts.empty()) return matching;
        ++iteration;

        // B: Uniformly choose ONE rejection pair, then apply the removal policy.
        std::size_t index = 0;
        if (conflicts.size() > 1) {
            index = choice_selector
                ? choice_selector({DAChoiceKind::pair_order, iteration,
                                   conflicts.size(), conflicts, matching.get_agent_matchs()})
                : std::uniform_int_distribution<std::size_t>(0, conflicts.size() - 1)(rng);
            if (index >= conflicts.size()) throw std::out_of_range("DA pair choice out of range");
        }
        const auto &conflict = conflicts[index];
        std::size_t endpoint = 0;
        bool random_endpoint = true;
        if (removal_policy == DARemovalPolicy::history_priority) {
            const int left_round = first_retained_iteration[conflict.firm][conflict.left];
            const int right_round = first_retained_iteration[conflict.firm][conflict.right];
            if (left_round != 0 || right_round != 0) {
                // Retain a previously retained worker; if both have history, retain the older one.
                // Distinct workers cannot first be retained in the same iteration.
                endpoint = left_round == 0 ? 0
                    : right_round == 0 ? 1
                    : left_round > right_round ? 0 : 1;
                random_endpoint = false;
            }
        } else if (removal_policy == DARemovalPolicy::firm_preference) {
            const int left_score = firm_prefs[conflict.firm][conflict.left];
            const int right_score = firm_prefs[conflict.firm][conflict.right];
            // Higher scores are preferred. Equal scores retain the smaller worker ID.
            endpoint = left_score < right_score ? 0
                : right_score < left_score ? 1
                : conflict.left > conflict.right ? 0 : 1;
            random_endpoint = false;
        }
        if (random_endpoint) {
            endpoint = choice_selector
                ? choice_selector({DAChoiceKind::removal_endpoint, iteration, 2,
                                   {conflict}, matching.get_agent_matchs()})
                : static_cast<std::size_t>(choose_endpoint(rng));
        }
        if (endpoint >= 2) throw std::out_of_range("DA removal choice out of range");
        const int removed = endpoint == 0 ? conflict.left : conflict.right;
        if (trace) {
            for (std::size_t pair = 0; pair < conflicts.size(); ++pair) {
                for (int candidate : {conflicts[pair].left, conflicts[pair].right}) {
                    if (pair == index && candidate == removed) pending_branch = trace->branches.size();
                    trace->branches.push_back({node, std::nullopt, pair, candidate, {}, {}});
                }
            }
            deletions.push_back({conflict.firm, removed});
        }
        if (removal_policy == DARemovalPolicy::history_priority) {
            const int retained = endpoint == 0 ? conflict.right : conflict.left;
            auto &first_round = first_retained_iteration[conflict.firm][retained];
            if (first_round == 0) first_round = iteration;
        }

        // C: Retain every deletion in this firm's preferences for the next DA.
        // Other preferences stay unchanged. Each pass deletes a distinct edge,
        // so at most n_agents * n_firms deletions can occur.
        current_firm_prefs[conflict.firm][removed] = -INF;
    }
}

void resolve_colleague_conflicts(
    std::vector<std::set<int>> &firm_match,
    std::vector<int> &agent_match,
    std::vector<std::vector<bool>> &deleted,
    const std::vector<std::vector<int>> &agent_col_prefs,
    std::mt19937 &rng,
    int round,
    const DARandomChoiceSelector &choice_selector
)
{
    // Randomly permute all current rejection pairs across all firms.
    // Removing workers cannot introduce a new pair, so one pass is enough.
    auto conflicts = find_colleague_conflicts(firm_match, agent_col_prefs);
    if (choice_selector) {
        std::vector<DAConflict> ordered;
        while (conflicts.size() > 1) {
            const auto index = choice_selector({DAChoiceKind::pair_order, round,
                                               conflicts.size(), conflicts, agent_match});
            if (index >= conflicts.size()) throw std::out_of_range("DA pair-order choice out of range");
            ordered.push_back(conflicts[index]);
            conflicts.erase(conflicts.begin() + index);
        }
        ordered.insert(ordered.end(), conflicts.begin(), conflicts.end());
        conflicts = std::move(ordered);
    } else {
        std::shuffle(conflicts.begin(), conflicts.end(), rng);
    }
    std::uniform_int_distribution<int> choose_endpoint(0, 1);
    for (const auto &[firm, left, right] : conflicts) {
        if (agent_match[left] != firm || agent_match[right] != firm) continue;
        const auto endpoint = choice_selector
            ? choice_selector({DAChoiceKind::removal_endpoint, round, 2,
                               {{firm, left, right}}, agent_match})
            : static_cast<std::size_t>(choose_endpoint(rng));
        if (endpoint >= 2) throw std::out_of_range("DA removal choice out of range");
        const int removed = endpoint == 0 ? left : right;
        deleted[firm][removed] = true;
        firm_match[firm].erase(removed);
        agent_match[removed] = UNMATCHED;
    }
}
}

Matching doctor_dictator_algorithm(
    const int &n_agents,
    const int &n_firms,
    const std::vector<int> &firm_capacities,
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs,
    const std::vector<std::vector<int>> &agent_col_prefs,
    std::optional<unsigned int> seed
)
{
    std::mt19937 rng(seed.has_value() ? *seed : std::random_device{}());

    std::vector<int> agent_ids(n_agents);
    std::iota(agent_ids.begin(), agent_ids.end(), 0);
    std::shuffle(agent_ids.begin(), agent_ids.end(), rng);
    std::queue<int> agent_queue;
    for (int id : agent_ids) {
        agent_queue.push(id);
    }

    std::vector<std::set<int>> firm_match(n_firms);
    std::vector<std::set<FirmMatching>> unofferable_list(n_agents);

    while (!agent_queue.empty())
    {   

        int agent = agent_queue.front();
        agent_queue.pop();

        std::vector<FirmMatching> current_firm_match_subsets = create_current_firm_match_subsets(firm_match, firm_capacities);
        FirmMatching prefered_match = find_prefered_match(agent, agent_prefs[agent], agent_col_prefs[agent], current_firm_match_subsets, unofferable_list[agent]);
        if (prefered_match.first == -1) {
            continue;
        }
        unofferable_list[agent].emplace(prefered_match);
        if (is_firm_match_accept_propose(agent, prefered_match, firm_match[prefered_match.first], agent_prefs, firm_prefs, agent_col_prefs)) {
            std::set<int> firm_match_before = firm_match[prefered_match.first];
            std::set<int> firm_match_after = prefered_match.second;
            prefered_match.second.insert(agent);
            std::set<int> agent_deleted = find_agent_deleted(firm_match_before, firm_match_after);
                for (int a : agent_deleted) {
                    agent_queue.push(a);
                    unofferable_list[a].emplace(prefered_match.first, firm_match_after);
                }
            firm_match[prefered_match.first] = prefered_match.second;
        } else {
            agent_queue.push(agent);
        }
    }
    return Matching::from_firm_assignment(firm_match, n_agents);
}

Matching firm_dictator_algorithm(
    const int &n_agents,
    const int &n_firms,
    const std::vector<int> &firm_capacities,
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs,
    const std::vector<std::vector<int>> &agent_col_prefs
)
{
    std::vector<int> firm_ids(n_firms);
    std::iota(firm_ids.begin(), firm_ids.end(), 0);
    std::queue<int> firm_queue;
    for (int id : firm_ids) {
        firm_queue.push(id);
    }
    std::vector<std::set<int>> firm_match(n_firms);
    std::vector<int> single_agents(n_agents);
    std::iota(single_agents.begin(), single_agents.end(), 0);
    while (!firm_queue.empty())
    {   
        int firm = firm_queue.front();
        firm_queue.pop();

        std::set<int> match = {};
        int current_score = 0;
        auto candidates_map = generate_all_subsets_by_size(single_agents, firm_capacities[firm]);
        for (int size = firm_capacities[firm]; size >= 0; size--) {
            for (auto candidate_set : candidates_map[size]) {
                // Check if all agents in candidate_set would accept the proposal
                if (!agents_accept_match(candidate_set, firm, agent_prefs, firm_prefs, agent_col_prefs)) continue;
                int firm_tmp_score = compute_firm_score(candidate_set, firm_prefs[firm]);
                if (firm_tmp_score < current_score) continue;
                match = candidate_set;
                current_score = firm_tmp_score;
            }
        }
        firm_match[firm] = match;
        for (int agent : match) {
            single_agents.erase(std::remove(single_agents.begin(), single_agents.end(), agent), single_agents.end());
        }

        std::cout << "Firm " << firm << " matched agents: ";
        for (int agent : match) {
            std::cout << agent << " ";
        }
        std::cout << std::endl;
    }
    return Matching::from_firm_assignment(firm_match, n_agents);
}

Matching simple_match_algorithm(
    const int &n_agents,
    const int &n_firms,
    const std::vector<int> &firm_capacities,
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs,
    const std::vector<std::vector<int>> &agent_col_prefs
)
{
    std::vector<std::set<int>> firm_match(n_firms);
    std::vector<int> agent_match(n_agents, UNMATCHED);
    std::queue<int> q;
    for (int firm = 0; firm<n_firms; firm++) q.push(firm);
    while (q.size()) {
        int firm = q.front(); q.pop();
        // type1 blocking pairの導出
        int agent = find_best_type1_blocking_pair(firm, firm_match, agent_match, agent_prefs, firm_prefs, agent_col_prefs, firm_capacities);
        if (agent == -1) continue;

        // マッチングを確定
        int old_firm = agent_match[agent];
        if (old_firm != UNMATCHED) firm_match[old_firm].erase(agent);
        firm_match[firm].insert(agent);
        agent_match[agent] = firm;

        q.push(firm);
    }

    return Matching::from_firm_assignment(firm_match, n_agents);
}

Matching doctor_proposing_DA_algorithm(
    const int &n_agents,
    const int &n_firms,
    const std::vector<int> &firm_capacities,
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs
)
{
    // Min-heap: (preference_score, agent_id) → 先頭が最もスコアの低い（最悪の）エージェント
    using MinHeap = std::priority_queue<
        std::pair<int,int>,
        std::vector<std::pair<int,int>>,
        std::greater<std::pair<int,int>>
    >;
    std::vector<MinHeap> firm_heaps(n_firms);

    std::vector<std::vector<int>> agent_order(n_agents);
    #pragma omp parallel for
    for (int a = 0; a < n_agents; ++a) {
        std::vector<int> firms(n_firms);
        std::iota(firms.begin(), firms.end(), 0);
        std::sort(firms.begin(), firms.end(), [&](int f1, int f2){
            return agent_prefs[a][f1] > agent_prefs[a][f2];
        });
        agent_order[a] = firms;
    }
    std::vector<int> next_idx(n_agents, 0);
    std::queue<int> free_agents;
    for (int a = 0; a < n_agents; ++a) free_agents.push(a);

    while (!free_agents.empty()) {
        int agent = free_agents.front();
        free_agents.pop();
        if (next_idx[agent] >= n_firms) continue;
        int firm = agent_order[agent][next_idx[agent]];
        next_idx[agent]++;

        // Sorted preferences: no remaining firm is acceptable to this agent.
        if (agent_prefs[agent][firm] <= 0) continue;
        if (firm_capacities[firm] <= 0 || firm_prefs[firm][agent] <= 0) {
            free_agents.push(agent);
            continue;
        }

        if ((int)firm_heaps[firm].size() < firm_capacities[firm]) {
            // firmに空きがあれば受け入れ
            firm_heaps[firm].push({firm_prefs[firm][agent], agent});
        } else {
            // min-heapの先頭 = 最もスコアの低いエージェント → O(1)
            auto [worst_score, worst_agent] = firm_heaps[firm].top();
            if (firm_prefs[firm][agent] > worst_score) {
                firm_heaps[firm].pop();  // worst_agentを除去 → O(log C)
                firm_heaps[firm].push({firm_prefs[firm][agent], agent});  // O(log C)
                free_agents.push(worst_agent);
            } else {
                free_agents.push(agent);
            }
        }
    }

    // heapをsetに変換してマッチングを構築
    std::vector<std::set<int>> firm_match(n_firms);
    #pragma omp parallel for
    for (int f = 0; f < n_firms; ++f) {
        while (!firm_heaps[f].empty()) {
            firm_match[f].insert(firm_heaps[f].top().second);
            firm_heaps[f].pop();
        }
    }
    return Matching::from_firm_assignment(firm_match, n_agents);
}

Matching firm_proposing_DA_algorithm(
    const int &n_agents,
    const int &n_firms,
    const std::vector<int> &firm_capacities,
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs
)
{
    std::vector<std::vector<int>> firm_order(n_firms);
    #pragma omp parallel for
    for (int f = 0; f < n_firms; ++f) {
        std::vector<int> agents(n_agents);
        std::iota(agents.begin(), agents.end(), 0);
        std::sort(agents.begin(), agents.end(), [&](int a1, int a2){
            if (firm_prefs[f][a1] == firm_prefs[f][a2]) return a1 < a2;
            return firm_prefs[f][a1] > firm_prefs[f][a2];
        });
        firm_order[f] = agents;
    }

    std::vector<std::set<int>> firm_match(n_firms);
    std::vector<int> agent_match(n_agents, UNMATCHED);
    std::vector<int> next_idx(n_firms, 0);
    std::queue<int> free_firms;
    for (int f = 0; f < n_firms; ++f) {
        if (firm_capacities[f] > 0) free_firms.push(f);
    }

    while (!free_firms.empty()) {
        int firm = free_firms.front();
        free_firms.pop();

        // 空きがある限り、まだ提案していないエージェントに選好順で提案
        while ((int)firm_match[firm].size() < firm_capacities[firm]
               && next_idx[firm] < n_agents) {
            int agent = firm_order[firm][next_idx[firm]];
            next_idx[firm]++;

            // これ以降も負のスコアなので、この企業の提案を終了
            if (firm_prefs[firm][agent] <= 0) break;
            if (agent_prefs[agent][firm] <= 0) continue;

            int old_firm = agent_match[agent];
            if (old_firm != UNMATCHED) {
                // 同順位の場合は現在の企業を維持
                if (agent_prefs[agent][firm] <= agent_prefs[agent][old_firm]) continue;

                // 満員だった企業に空きができた場合のみ再度キューに追加
                if ((int)firm_match[old_firm].size() == firm_capacities[old_firm]) {
                    free_firms.push(old_firm);
                }
                firm_match[old_firm].erase(agent);
            }

            firm_match[firm].insert(agent);
            agent_match[agent] = firm;
        }
    }

    return Matching::from_firm_assignment(firm_match, n_agents);
}

DASearchTree recursive_doctor_proposing_DA_algorithm(
    const int &n_agents, const int &n_firms,
    const std::vector<int> &firm_capacities,
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs,
    const std::vector<std::vector<int>> &agent_col_prefs
)
{
    return recursive_DA(n_agents, n_firms, firm_capacities, agent_prefs, firm_prefs,
                        agent_col_prefs, doctor_proposing_DA_algorithm);
}

DASearchTree recursive_firm_proposing_DA_algorithm(
    const int &n_agents, const int &n_firms,
    const std::vector<int> &firm_capacities,
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs,
    const std::vector<std::vector<int>> &agent_col_prefs
)
{
    return recursive_DA(n_agents, n_firms, firm_capacities, agent_prefs, firm_prefs,
                        agent_col_prefs, firm_proposing_DA_algorithm);
}

DASearchTree trace_iterated_doctor_proposing_DA_algorithm(
    const int &n_agents, const int &n_firms,
    const std::vector<int> &firm_capacities,
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs,
    const std::vector<std::vector<int>> &agent_col_prefs,
    std::optional<unsigned int> seed,
    const DARandomChoiceSelector &choice_selector
)
{
    DASearchTree tree;
    iterated_DA(n_agents, n_firms, firm_capacities, agent_prefs, firm_prefs,
                agent_col_prefs, seed, choice_selector, doctor_proposing_DA_algorithm,
                DARemovalPolicy::random, &tree);
    return tree;
}

DASearchTree trace_iterated_firm_proposing_DA_algorithm(
    const int &n_agents, const int &n_firms,
    const std::vector<int> &firm_capacities,
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs,
    const std::vector<std::vector<int>> &agent_col_prefs,
    std::optional<unsigned int> seed,
    const DARandomChoiceSelector &choice_selector
)
{
    DASearchTree tree;
    iterated_DA(n_agents, n_firms, firm_capacities, agent_prefs, firm_prefs,
                agent_col_prefs, seed, choice_selector, firm_proposing_DA_algorithm,
                DARemovalPolicy::random, &tree);
    return tree;
}

Matching iterated_doctor_proposing_DA_algorithm(
    const int &n_agents,
    const int &n_firms,
    const std::vector<int> &firm_capacities,
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs,
    const std::vector<std::vector<int>> &agent_col_prefs,
    std::optional<unsigned int> seed,
    const DARandomChoiceSelector &choice_selector
)
{
    return iterated_DA(n_agents, n_firms, firm_capacities, agent_prefs, firm_prefs,
                       agent_col_prefs, seed, choice_selector, doctor_proposing_DA_algorithm);
}

Matching iterated_firm_proposing_DA_algorithm(
    const int &n_agents,
    const int &n_firms,
    const std::vector<int> &firm_capacities,
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs,
    const std::vector<std::vector<int>> &agent_col_prefs,
    std::optional<unsigned int> seed,
    const DARandomChoiceSelector &choice_selector
)
{
    return iterated_DA(n_agents, n_firms, firm_capacities, agent_prefs, firm_prefs,
                       agent_col_prefs, seed, choice_selector, firm_proposing_DA_algorithm);
}

Matching iterated_doctor_proposing_DA_history_priority_algorithm(
    const int &n_agents,
    const int &n_firms,
    const std::vector<int> &firm_capacities,
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs,
    const std::vector<std::vector<int>> &agent_col_prefs,
    std::optional<unsigned int> seed,
    const DARandomChoiceSelector &choice_selector
)
{
    return iterated_DA(n_agents, n_firms, firm_capacities, agent_prefs, firm_prefs,
                       agent_col_prefs, seed, choice_selector, doctor_proposing_DA_algorithm,
                       DARemovalPolicy::history_priority);
}

Matching iterated_firm_proposing_DA_history_priority_algorithm(
    const int &n_agents,
    const int &n_firms,
    const std::vector<int> &firm_capacities,
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs,
    const std::vector<std::vector<int>> &agent_col_prefs,
    std::optional<unsigned int> seed,
    const DARandomChoiceSelector &choice_selector
)
{
    return iterated_DA(n_agents, n_firms, firm_capacities, agent_prefs, firm_prefs,
                       agent_col_prefs, seed, choice_selector, firm_proposing_DA_algorithm,
                       DARemovalPolicy::history_priority);
}

Matching iterated_doctor_proposing_DA_firm_preference_algorithm(
    const int &n_agents,
    const int &n_firms,
    const std::vector<int> &firm_capacities,
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs,
    const std::vector<std::vector<int>> &agent_col_prefs,
    std::optional<unsigned int> seed,
    const DARandomChoiceSelector &choice_selector
)
{
    return iterated_DA(n_agents, n_firms, firm_capacities, agent_prefs, firm_prefs,
                       agent_col_prefs, seed, choice_selector, doctor_proposing_DA_algorithm,
                       DARemovalPolicy::firm_preference);
}

Matching iterated_firm_proposing_DA_firm_preference_algorithm(
    const int &n_agents,
    const int &n_firms,
    const std::vector<int> &firm_capacities,
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs,
    const std::vector<std::vector<int>> &agent_col_prefs,
    std::optional<unsigned int> seed,
    const DARandomChoiceSelector &choice_selector
)
{
    return iterated_DA(n_agents, n_firms, firm_capacities, agent_prefs, firm_prefs,
                       agent_col_prefs, seed, choice_selector, firm_proposing_DA_algorithm,
                       DARemovalPolicy::firm_preference);
}

Matching modified_firm_proposing_DA_algorithm(
    const int &n_agents,
    const int &n_firms,
    const std::vector<int> &firm_capacities,
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs,
    const std::vector<std::vector<int>> &agent_col_prefs,
    std::optional<unsigned int> seed,
    const DARandomChoiceSelector &choice_selector
)
{
    std::mt19937 rng(seed.has_value() ? *seed : std::random_device{}());
    std::vector<std::vector<int>> firm_order(n_firms);
    for (int firm = 0; firm < n_firms; ++firm) {
        auto &order = firm_order[firm];
        order.resize(n_agents);
        std::iota(order.begin(), order.end(), 0);
        std::sort(order.begin(), order.end(), [&](int left, int right) {
            if (firm_prefs[firm][left] == firm_prefs[firm][right]) return left < right;
            return firm_prefs[firm][left] > firm_prefs[firm][right];
        });
    }

    std::vector<std::set<int>> firm_match(n_firms);
    std::vector<int> agent_match(n_agents, UNMATCHED);
    std::vector<int> next_idx(n_firms, 0);
    std::vector<std::vector<bool>> deleted(n_firms, std::vector<bool>(n_agents, false));
    int round = 0;

    while (true) {
        // A: Decide all offers from the matching at the START of the round.
        // Resolve offers without altering vacancies until every firm has acted.
        auto next_agent_match = agent_match;
        bool made_proposal = false;
        for (int firm = 0; firm < n_firms; ++firm) {
            if (static_cast<int>(firm_match[firm].size()) >= firm_capacities[firm]) continue;
            while (next_idx[firm] < n_agents
                   && deleted[firm][firm_order[firm][next_idx[firm]]]) ++next_idx[firm];
            if (next_idx[firm] == n_agents) continue;

            const int candidate = firm_order[firm][next_idx[firm]++];
            if (firm_prefs[firm][candidate] <= 0) {
                // The remaining candidates are also unacceptable to this firm.
                next_idx[firm] = n_agents;
                continue;
            }
            made_proposal = true;
            if (agent_prefs[candidate][firm] <= 0) continue;

            const int current_offer = next_agent_match[candidate];
            if (current_offer == UNMATCHED
                || agent_prefs[candidate][firm] > agent_prefs[candidate][current_offer]) {
                next_agent_match[candidate] = firm;
            }
        }
        if (!made_proposal) break;

        agent_match = std::move(next_agent_match);
        for (auto &agents : firm_match) agents.clear();
        for (int agent = 0; agent < n_agents; ++agent) {
            if (agent_match[agent] != UNMATCHED) firm_match[agent_match[agent]].insert(agent);
        }

        // B: Resolve every rejection pair, retaining the proposal history.
        resolve_colleague_conflicts(firm_match, agent_match, deleted, agent_col_prefs, rng, ++round, choice_selector);
    }

    return Matching::from_firm_assignment(firm_match, n_agents);
}

Matching modified_worker_proposing_DA_algorithm(
    const int &n_agents,
    const int &n_firms,
    const std::vector<int> &firm_capacities,
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs,
    const std::vector<std::vector<int>> &agent_col_prefs,
    std::optional<unsigned int> seed,
    const DARandomChoiceSelector &choice_selector
)
{
    std::mt19937 rng(seed.has_value() ? *seed : std::random_device{}());
    std::vector<std::vector<int>> worker_order(n_agents);
    for (int worker = 0; worker < n_agents; ++worker) {
        auto &order = worker_order[worker];
        order.resize(n_firms);
        std::iota(order.begin(), order.end(), 0);
        std::sort(order.begin(), order.end(), [&](int left, int right) {
            if (agent_prefs[worker][left] == agent_prefs[worker][right]) return left < right;
            return agent_prefs[worker][left] > agent_prefs[worker][right];
        });
    }

    std::vector<std::set<int>> firm_match(n_firms);
    std::vector<int> agent_match(n_agents, UNMATCHED);
    std::vector<int> next_idx(n_agents, 0);
    std::vector<std::vector<bool>> deleted(n_firms, std::vector<bool>(n_agents, false));
    int round = 0;

    while (true) {
        // A: Only workers unmatched at the START of the round may propose.
        // Firms decide after collecting all offers and their current incumbents.
        std::vector<std::vector<int>> candidates(n_firms);
        for (int firm = 0; firm < n_firms; ++firm) {
            candidates[firm].assign(firm_match[firm].begin(), firm_match[firm].end());
        }
        bool made_proposal = false;
        for (int worker = 0; worker < n_agents; ++worker) {
            if (agent_match[worker] != UNMATCHED) continue;
            while (next_idx[worker] < n_firms
                   && deleted[worker_order[worker][next_idx[worker]]][worker]) ++next_idx[worker];
            if (next_idx[worker] == n_firms) continue;

            const int firm = worker_order[worker][next_idx[worker]++];
            if (agent_prefs[worker][firm] <= 0) {
                next_idx[worker] = n_firms;
                continue;
            }
            made_proposal = true;
            if (firm_prefs[firm][worker] <= 0) continue;
            candidates[firm].push_back(worker);
        }
        if (!made_proposal) break;

        std::vector<int> next_agent_match(n_agents, UNMATCHED);
        for (int firm = 0; firm < n_firms; ++firm) {
            auto &workers = candidates[firm];
            std::sort(workers.begin(), workers.end(), [&](int left, int right) {
                if (firm_prefs[firm][left] != firm_prefs[firm][right]) {
                    return firm_prefs[firm][left] > firm_prefs[firm][right];
                }
                const bool left_incumbent = agent_match[left] == firm;
                const bool right_incumbent = agent_match[right] == firm;
                if (left_incumbent != right_incumbent) return left_incumbent;
                return left < right;
            });
            firm_match[firm].clear();
            for (int worker : workers) {
                if (static_cast<int>(firm_match[firm].size()) >= firm_capacities[firm]) break;
                firm_match[firm].insert(worker);
                next_agent_match[worker] = firm;
            }
        }
        agent_match = std::move(next_agent_match);

        // B: Permanently exclude the chosen worker only from this firm.
        resolve_colleague_conflicts(firm_match, agent_match, deleted, agent_col_prefs, rng, ++round, choice_selector);
    }

    return Matching::from_firm_assignment(firm_match, n_agents);
}
