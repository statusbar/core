// Copyright 2026 Jeff Koftinoff <jeff.koftinoff@statusbar.com>
// SPDX-License-Identifier: MIT

// EXPECT_EQ and EXPECT_NE: each argument is evaluated once, whatever the
// comparison finds.

#include "statusbar/test/test.hpp"

#include <string>
#include <string_view>

namespace {

/// A value that counts how often it is asked for.
struct Counted
{
    int asked{0};
    auto next() -> int { return ++asked; }
};

/// A name for the two sides of a comparison this file makes fail on
/// purpose: the line the test kit prints for it says where it comes from.
constexpr char const* MADE_TO_FAIL = "made to fail by test_expect_test";

}  // namespace

TEST(expect, eq_asks_for_each_argument_once_when_they_are_equal)
{
    Counted left;
    Counted right;
    EXPECT_EQ(left.next(), right.next());
    EXPECT_EQ(left.asked, 1);
    EXPECT_EQ(right.asked, 1);
}

TEST(expect, ne_asks_for_each_argument_once_when_they_differ)
{
    Counted left;
    Counted right{.asked = 5};
    EXPECT_NE(left.next(), right.next());
    EXPECT_EQ(left.asked, 1);
    EXPECT_EQ(right.asked, 6);
}

TEST(expect, the_comparison_behind_eq_asks_once_and_says_no_when_they_differ)
{
    using statusbar::test::detail::holds_eq;
    Counted left;
    Counted right{.asked = 5};
    EXPECT_FALSE(holds_eq(MADE_TO_FAIL, MADE_TO_FAIL, left.next(), right.next(), __FILE__, __LINE__));
    EXPECT_EQ(left.asked, 1);
    EXPECT_EQ(right.asked, 6);
    EXPECT_TRUE(holds_eq("1", "1", 1, 1, __FILE__, __LINE__));
}

TEST(expect, the_comparison_behind_ne_asks_once_and_says_no_when_they_are_equal)
{
    using statusbar::test::detail::holds_ne;
    Counted left;
    Counted right;
    EXPECT_FALSE(holds_ne(MADE_TO_FAIL, MADE_TO_FAIL, left.next(), right.next(), __FILE__, __LINE__));
    EXPECT_EQ(left.asked, 1);
    EXPECT_EQ(right.asked, 1);
    EXPECT_TRUE(holds_ne("1", "2", 1, 2, __FILE__, __LINE__));
}

// A failed EXPECT can be caught only where it throws: without exceptions it
// marks the running test failed and returns, and this test would fail itself.
#if __cpp_exceptions
TEST(expect, eq_and_ne_ask_for_each_argument_once_when_they_fail)
{
    Counted left;
    Counted right;
    int caught = 0;
    try {
        EXPECT_EQ(left.next(), 7);
    } catch (statusbar::test::TestFailedException const&) {
        ++caught;
    }
    try {
        EXPECT_NE(right.next(), 1);
    } catch (statusbar::test::TestFailedException const&) {
        ++caught;
    }
    EXPECT_EQ(caught, 2);
    EXPECT_EQ(left.asked, 1);
    EXPECT_EQ(right.asked, 1);
}
#endif

TEST(expect, a_view_of_a_temporary_is_compared_while_the_temporary_lives)
{
    auto const made = [] { return std::string{"a string long enough to be on the heap, not in the object"}; };
    EXPECT_EQ(std::string_view{made()}, std::string_view{made()});
    EXPECT_NE(std::string_view{made()}, std::string_view{"another"});
}

TEST_MAIN(statusbar_test, test_expect_test)
