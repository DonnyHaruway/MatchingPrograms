#include "Matching.hpp"
#include "CommonTypes.hpp"
#include <climits>
#include <iterator>
#include <algorithm>

using namespace MatchingTypes;

namespace {
bool has_no_colleague_rejections(
    const std::set<int> &agents,
    const std::vector<std::vector<int>> &agent_col_prefs
)
{
    for (auto left = agents.begin(); left != agents.end(); ++left) {
        for (auto right = std::next(left); right != agents.end(); ++right) {
            if (agent_col_prefs[*left][*right] == -INF
                || agent_col_prefs[*right][*left] == -INF) return false;
        }
    }
    return true;
}
}

Matching::Matching(
    const std::vector<int> &agent_matchs,
    const std::vector<std::set<int>> &firm_matchs
)
    : agent_matchs(agent_matchs), firm_matchs(firm_matchs), n_agent(agent_matchs.size()), n_firm(firm_matchs.size())
{
    agent_col_matchs.resize(n_agent);
    for (int i = 0; i < n_agent; ++i)
    {
        int firm = agent_matchs[i];
        if (firm == UNMATCHED) continue;
        for (int other_agent : firm_matchs[firm])
        {
            if (other_agent != i)
            {
                agent_col_matchs[i].insert(other_agent);
            }
        }
    }
}

Matching Matching::from_firm_assignment(
    const std::vector<std::set<int>> &input_firm_match,
    const int &n_agents
)
{
    std::vector<int> agent_matchs(n_agents, UNMATCHED);
    std::vector<std::set<int>> firm_match;

    for (int firm_id = 0; firm_id < input_firm_match.size(); ++firm_id)
    {
        const auto &agents = input_firm_match[firm_id];
        std::set<int> firm_agents;
        for (int agent : agents) {
            agent_matchs[agent] = firm_id;
            firm_agents.insert(agent);
        }
        firm_match.push_back(firm_agents);
    }

    return Matching(agent_matchs, firm_match);
}

void Matching::compute_scores(
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs,
    const std::vector<std::vector<int>> &agent_col_prefs
)
{
    if (scores_computed) return;
    agent_scores.resize(n_agent, 0);
    #pragma omp parallel for
    for (int agent = 0; agent < n_agent; agent++)
    {
        agent_scores[agent] = compute_agent_score(
            agent_matchs[agent],
            agent_col_matchs[agent],
            agent_prefs[agent],
            agent_col_prefs[agent]
        );
    }

    firm_scores.resize(n_firm, 0);
    #pragma omp parallel for
    for (int firm = 0; firm < n_firm; firm++)
    {
        firm_scores[firm] = compute_firm_score(firm_matchs[firm], firm_prefs[firm]);
        
    }
    scores_computed = true;
}

bool Matching::is_individually_rational(
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs,
    const std::vector<std::vector<int>> &agent_col_prefs
)
{
    // Scores remain available to callers, but acceptance is checked per match.
    // An unacceptable incumbent cannot be offset by another incumbent's score.
    compute_scores(agent_prefs, firm_prefs, agent_col_prefs);
    for (int worker = 0; worker < n_agent; ++worker) {
        const int firm = agent_matchs[worker];
        if (firm != UNMATCHED && (agent_prefs[worker][firm] <= 0
            || firm_prefs[firm][worker] <= 0)) return false;
    }
    for (const auto &team : firm_matchs)
        if (!has_no_colleague_rejections(team, agent_col_prefs)) return false;
    return true;
}

namespace {
enum class Stability { weak, ordinary, strong };

std::vector<std::pair<int, int>> find_blocking_pairs(
    const Matching &matching, Stability definition,
    const std::vector<std::vector<int>> &workers,
    const std::vector<std::vector<int>> &firms,
    const std::vector<std::vector<int>> &colleagues,
    const std::vector<int> &capacities)
{
    std::vector<std::pair<int, int>> result;
    const auto &assignment = matching.get_agent_matchs();
    const auto &teams = matching.get_firm_matchs();
    for (int firm = 0; firm < static_cast<int>(teams.size()); ++firm) {
        const auto &team = teams[firm];
        if (capacities[firm] <= 0 || team.size() > static_cast<std::size_t>(capacities[firm])) continue;
        for (int worker = 0; worker < static_cast<int>(assignment.size()); ++worker) {
            const int current = assignment[worker];
            if (current == firm || workers[worker][firm] <= (current == UNMATCHED ? 0 : workers[worker][current])) continue;
            auto replacement_feasible = [&](int removed) {
                auto after = team;
                after.erase(removed);
                after.insert(worker);
                return has_no_colleague_rejections(after, colleagues);
            };
            const bool vacancy = team.size() < static_cast<std::size_t>(capacities[firm]);
            bool blocks = false;
            if (vacancy && firms[firm][worker] > 0) {
                auto after = team;
                after.insert(worker);
                blocks = has_no_colleague_rejections(after, colleagues);
            }
            if (!blocks && definition == Stability::strong) {
                // Exactly one incumbent can be removed, including at a firm with vacancies.
                for (int incumbent : team)
                    if (firms[firm][worker] > firms[firm][incumbent] && replacement_feasible(incumbent)) {
                        blocks = true;
                        break;
                    }
            } else if (!blocks && !vacancy && !team.empty()) {
                const int worst = *std::min_element(team.begin(), team.end(), [&](int a, int b) {
                    return firms[firm][a] < firms[firm][b];
                });
                if (firms[firm][worker] > firms[firm][worst]) {
                    blocks = definition == Stability::ordinary ? replacement_feasible(worst)
                        : std::all_of(team.begin(), team.end(), replacement_feasible);
                }
            }
            if (blocks) result.emplace_back(worker, firm);
        }
    }
    return result;
}

bool within_capacities(const Matching &matching, const std::vector<int> &capacities)
{
    const auto &teams = matching.get_firm_matchs();
    for (std::size_t f = 0; f < teams.size(); ++f)
        if (capacities[f] < 0 || teams[f].size() > static_cast<std::size_t>(capacities[f])) return false;
    return true;
}
} // namespace

std::vector<std::pair<int,int>> Matching::weakly_blocking_pairs(
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs,
    const std::vector<std::vector<int>> &agent_col_prefs,
    const std::vector<int> &firm_capacities)
{
    return find_blocking_pairs(*this, Stability::weak, agent_prefs, firm_prefs, agent_col_prefs, firm_capacities);
}

bool Matching::is_weakly_stable(
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs,
    const std::vector<std::vector<int>> &agent_col_prefs,
    const std::vector<int> &firm_capacities)
{
    return within_capacities(*this, firm_capacities)
        && is_individually_rational(agent_prefs, firm_prefs, agent_col_prefs)
        && weakly_blocking_pairs(agent_prefs, firm_prefs, agent_col_prefs, firm_capacities).empty();
}

std::vector<std::pair<int,int>> Matching::blocking_pairs(
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs,
    const std::vector<std::vector<int>> &agent_col_prefs,
    const std::vector<int> &firm_capacities)
{
    return find_blocking_pairs(*this, Stability::ordinary, agent_prefs, firm_prefs, agent_col_prefs, firm_capacities);
}

bool Matching::is_stable(
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs,
    const std::vector<std::vector<int>> &agent_col_prefs,
    const std::vector<int> &firm_capacities)
{
    return within_capacities(*this, firm_capacities)
        && is_individually_rational(agent_prefs, firm_prefs, agent_col_prefs)
        && blocking_pairs(agent_prefs, firm_prefs, agent_col_prefs, firm_capacities).empty();
}

std::vector<std::pair<int,int>> Matching::strongly_blocking_pairs(
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs,
    const std::vector<std::vector<int>> &agent_col_prefs,
    const std::vector<int> &firm_capacities)
{
    return find_blocking_pairs(*this, Stability::strong, agent_prefs, firm_prefs, agent_col_prefs, firm_capacities);
}

bool Matching::is_strongly_stable(
    const std::vector<std::vector<int>> &agent_prefs,
    const std::vector<std::vector<int>> &firm_prefs,
    const std::vector<std::vector<int>> &agent_col_prefs,
    const std::vector<int> &firm_capacities)
{
    return within_capacities(*this, firm_capacities)
        && is_individually_rational(agent_prefs, firm_prefs, agent_col_prefs)
        && strongly_blocking_pairs(agent_prefs, firm_prefs, agent_col_prefs, firm_capacities).empty();
}

void Matching::print() const
{
    std::cout << "=== Matching Information ===\n";

    std::cout << "\n[Agent Match]\n";
    for (int i = 0; i < n_agent; ++i)
    {
        std::cout << "  Agent " << i << " → Firm ";
        if (agent_matchs[i] == UNMATCHED)
            std::cout << "unmatched";
        else
            std::cout << agent_matchs[i];
        std::cout << "\n";
    }

    std::cout << "\n[Firm Match]\n";
    for (int i = 0; i < n_firm; ++i)
    {
        std::cout << "  Firm " << i << " ← ";
        if (firm_matchs[i].size() == 0)
        {
            std::cout << "unmatched";
        }
        else
        {
            for (int a : firm_matchs[i])
                std::cout << a << " ";
        }
        std::cout << "\n";
    }

    std::cout << "\n[Agent Colleagues]\n";
    for (int i = 0; i < n_agent; ++i)
    {
        std::cout << "  Agent " << i << " has colleagues: ";
        if (agent_col_matchs[i].size() == 0)
        {
            std::cout << "none";
        }
        else
        {
            for (int c : agent_col_matchs[i])
                std::cout << c << " ";
        }
        std::cout << "\n";
    }

    if (scores_computed)
    {
        std::cout << "\n[Agent Scores]\n";
        for (int i = 0; i < n_agent; ++i)
        {
            std::cout << "  Agent " << i << ": " << agent_scores[i] << "\n";
        }

        std::cout << "\n[Firm Scores]\n";
        for (int i = 0; i < n_firm; ++i)
        {
            std::cout << "  Firm " << i << ": " << firm_scores[i] << "\n";
        }
    }
    else
    {
        std::cout << "\n[Scores not computed yet]\n";
    }

    std::cout << "=============================\n";
}

bool Matching::operator==(const Matching &other) const
{
    // agent_matchsとfirm_matchsが両方とも等しければ、trueを返す
    return this->agent_matchs == other.agent_matchs &&
            this->firm_matchs == other.firm_matchs;
}

bool operator!=(const Matching &lhs, const Matching &rhs)
{
    return !(lhs == rhs);
}

// アクセッサ
const std::vector<int> &Matching::get_agent_matchs() const
{
    return agent_matchs;
};
const std::vector<std::set<int>> &Matching::get_firm_matchs() const
{
    return firm_matchs;
};
const std::vector<std::set<int>> &Matching::get_agent_col_matchs() const
{
    return agent_col_matchs;
}

const std::vector<int> &Matching::get_agent_scores() const
{
    if (!scores_computed)
    {
        throw std::runtime_error("Agent scores have not been computed yet.");
    }
    return agent_scores;
}
const std::vector<int> &Matching::get_firm_scores() const
{
    if (!scores_computed)
    {
        throw std::runtime_error("Firm scores have not been computed yet.");
    }
    return firm_scores;
}
