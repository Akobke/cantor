#include "TestHarness.h"

int main (int argc, char** argv)
{
    const char* filter = argc > 1 ? argv[1] : nullptr;
    int run = 0;
    for (auto& c : cantor_test::registry())
    {
        if (filter && ! std::strstr (c.name, filter))
            continue;
        const int before = cantor_test::failures();
        c.fn();
        std::printf ("%s %s\n", cantor_test::failures() == before ? "[ OK ]" : "[FAIL]", c.name);
        ++run;
    }
    std::printf ("%d tests, %d failed checks\n", run, cantor_test::failures());
    return cantor_test::failures() == 0 && run > 0 ? 0 : 1;
}
