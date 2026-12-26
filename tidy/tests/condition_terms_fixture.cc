// Fixture for statusbar-condition-terms. run-tidy-tests.sh asserts the exact
// lines reported here. Named .cc so the gate, which reads *.cpp, *.hpp and
// *.h of a change, does not refuse what this file exists to hold.

auto call(int x) -> bool;

// The if is the macro's, and so is its condition: not the caller's to move.
#define UNLESS_ALL(a, b, c) if (!((a) && (b) && (c)))
// Terms that a macro holds are terms of the if that uses it all the same.
#define THREE(a, b, c) ((a) && (b) && (c))

// Each decision of reported() joins three terms or more.
auto reported(bool a, bool b, bool c, bool d, int n) -> int
{
    if (a && b && c) {
        n = 1;
    }
    if (a || (b && !c)) {
        n = 2;
    }
    if ((n < 3) && (a || b) && call(n) && d) {
        n = 3;
    }
    while (a && b && (n < 10)) {
        ++n;
    }
    do {
        ++n;
    } while ((n < 20) || a || b);
    for (int i = 0; (i < n) && a && b; ++i) {
        ++n;
    }
    if (int const twice = n * 2; (twice > 4) && a && b) {
        n = twice;
    }
    if (THREE(a, b, c) && d) {
        n = 6;
    }
    return (a && b && c) ? n : 0;
}

// Nothing in silent() is reported.
auto silent(bool a, bool b, bool c, int n) -> bool
{
    if (a && b) {
        n = 1;
    }
    if (!(a || b)) {
        n = 2;
    }
    if (call(n)) {
        n = 3;
    }
    if constexpr (sizeof(int) >= 2 && sizeof(long) >= 4 && sizeof(char) == 1) {
        n = 4;
    }
    UNLESS_ALL(a, b, c)
    {
        n = 5;
    }
    if (a && b && c) {  // NOLINT(statusbar-condition-terms): shows that a mark silences it
        n = 7;
    }
    bool const named = a && b && c;
    return named && (n > 0) && call(n);
}

template <typename T>
auto in_a_template(T a, T b, T c) -> int
{
    if (a && b && c) {
        return 1;
    }
    return 0;
}

auto uses_the_template() -> int
{
    return in_a_template(true, false, true) + in_a_template(1, 2, 3);
}
