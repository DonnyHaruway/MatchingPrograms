#include <gtest/gtest.h>
#include "Matching.hpp"
#include "CommonTypes.hpp"

using namespace std;
using namespace MatchingTypes;

TEST(ThesisStability, IndividualRationalityChecksEachSideOfEachMatch)
{
    auto matching = Matching::from_firm_assignment({{0, 1}}, 2);
    const vector<vector<int>> colleagues = {{0, 10}, {10, 0}};
    EXPECT_FALSE(matching.is_individually_rational({{1}, {1}}, {{3, -1}}, colleagues));
    // Even positive colleague scores cannot offset an unacceptable firm.
    EXPECT_FALSE(matching.is_individually_rational({{1}, {-1}}, {{3, 1}}, colleagues));
    EXPECT_TRUE(matching.is_individually_rational({{1}, {1}}, {{3, 1}}, colleagues));
}

TEST(ThesisStability, RemovingTwoIncumbentsIsNeverABlockingDeviation)
{
    auto matching = Matching::from_firm_assignment({{0, 1, 2}}, 4);
    const vector<vector<int>> workers = {{1}, {1}, {1}, {1}}, firms = {{3, 2, 1, 7}};
    vector<vector<int>> colleagues(4, vector<int>(4, 0));
    colleagues[3][1] = colleagues[1][3] = colleagues[3][2] = colleagues[2][3] = -INF;
    EXPECT_TRUE(matching.is_strongly_stable(workers, firms, colleagues, {3}));
    EXPECT_TRUE(matching.is_stable(workers, firms, colleagues, {3}));
    EXPECT_TRUE(matching.is_weakly_stable(workers, firms, colleagues, {3}));
    EXPECT_TRUE(matching.strongly_blocking_pairs(workers, firms, colleagues, {3}).empty());
}

TEST(ThesisStability, StrongStabilityAllowsOneReplacementEvenWithVacancies)
{
    auto matching = Matching::from_firm_assignment({{0}}, 2);
    const vector<vector<int>> workers = {{1}, {1}}, firms = {{1, 2}}, colleagues = {{0, -INF}, {-INF, 0}};
    EXPECT_FALSE(matching.is_strongly_stable(workers, firms, colleagues, {2}));
    EXPECT_TRUE(matching.is_stable(workers, firms, colleagues, {2}));
    EXPECT_TRUE(matching.is_weakly_stable(workers, firms, colleagues, {2}));
}

TEST(ThesisStability, WeakStabilityRequiresEveryReplacementToBeFeasible)
{
    auto matching = Matching::from_firm_assignment({{0, 1}}, 3);
    const vector<vector<int>> workers = {{1}, {1}, {1}}, firms = {{3, 1, 2}};
    const vector<vector<int>> colleagues = {{0, 0, 0}, {0, 0, -INF}, {0, -INF, 0}};
    EXPECT_FALSE(matching.is_strongly_stable(workers, firms, colleagues, {2}));
    EXPECT_FALSE(matching.is_stable(workers, firms, colleagues, {2}));
    EXPECT_TRUE(matching.is_weakly_stable(workers, firms, colleagues, {2}));
}
