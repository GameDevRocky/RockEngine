#include <gtest/gtest.h>

#include <cstdio>
#include <cstdlib>
#include <memory>

#include "Engine.hpp"
#include "engine/core/System.hpp"

namespace {

class LifetimeProbe final : public System {
public:
    std::weak_ptr<int> ObserveLifetime() const { return lifetime; }

private:
    std::shared_ptr<int> lifetime = std::make_shared<int>(0);
};
 
std::weak_ptr<int> TrackOwnedSystem(Container& world) {
    auto* probe = new LifetimeProbe();
    world.AddSystem(probe);
    return probe->ObserveLifetime();
}

int CheckShutdownWhilePlaying() {
    auto* engine = Engine::Get();
    if (!engine->GetEditorContainer()) {
        std::fputs("Test environment did not initialize the editor world\n", stderr);
        return EXIT_FAILURE;
    }

    engine->EnterPlayMode();
    if (!engine->GetRuntimeContainer()) {
        std::fputs("Entering play mode did not create the runtime world\n", stderr);
        return EXIT_FAILURE;
    }
    const auto editorLifetime = TrackOwnedSystem(*engine->GetEditorContainer());
    const auto runtimeLifetime = TrackOwnedSystem(*engine->GetRuntimeContainer());

    engine->Shutdown();

    if (!runtimeLifetime.expired()) {
        std::fputs("Shutdown retained a runtime-world system\n", stderr);
    }
    if (!editorLifetime.expired()) {
        std::fputs("Shutdown retained an editor-world system\n", stderr);
    }
    return runtimeLifetime.expired() && editorLifetime.expired() ? EXIT_SUCCESS : EXIT_FAILURE;
}

TEST(EngineShutdownTest, ReleasesEditorAndRuntimeSystemsWhenStoppingDuringPlay) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    ASSERT_EXIT(std::_Exit(CheckShutdownWhilePlaying()), ::testing::ExitedWithCode(EXIT_SUCCESS), "");
}

}
