// loopo2-tests: runs every juce::UnitTest in this binary. Exit code 1 on failure.
//   loopo2-tests              all tests
//   loopo2-tests "Engine"     only tests whose name contains "Engine"

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <iostream>

int main (int argc, char* argv[])
{
    juce::ScopedJuceInitialiser_GUI juceInit;

    juce::UnitTestRunner runner;
    runner.setAssertOnFailure (false);

    juce::Array<juce::UnitTest*> selected;
    const juce::String filter = argc > 1 ? juce::String (argv[1]) : juce::String();
    for (auto* t : juce::UnitTest::getAllTests())
        if (filter.isEmpty() || t->getName().containsIgnoreCase (filter))
            selected.add (t);

    runner.runTests (selected);

    int failures = 0, passes = 0;
    for (int i = 0; i < runner.getNumResults(); ++i)
    {
        const auto* r = runner.getResult (i);
        failures += r->failures;
        passes += r->passes;
    }

    std::cout << "\n" << selected.size() << " test groups, " << passes << " checks passed, "
              << failures << " failed" << std::endl;
    return failures == 0 && ! selected.isEmpty() ? 0 : 1;
}
