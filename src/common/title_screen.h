#pragma once
#include <atomic>

namespace game {
// APT archives load on the game thread. The host UI reads this on the render thread.
inline std::atomic<bool> titleScreen{false};
}
