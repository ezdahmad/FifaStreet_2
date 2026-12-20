#pragma once
#include <atomic>
#include <filesystem>
#include <memory>

namespace kernel {
// Publish a fresh request on each movie open, including replays of the same clip.
// The regular VP6 still supplies audio, input handling and end-of-movie timing.
using MoviePath = std::shared_ptr<const std::filesystem::path>;
inline MoviePath startupMovie, introMovie;
inline std::atomic<MoviePath> movieRequest;
}
