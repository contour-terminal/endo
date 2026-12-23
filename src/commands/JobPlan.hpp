// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file JobPlan.hpp
/// @brief What the runner of pipelines hands to the jobs. Only for these two.

#include <core/platform/FileSystem.hpp>

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <commands/Endings.hpp>
#include <commands/PipeSupport.hpp>
#include <commands/Pipeline.hpp>
#include <platform/Process.hpp>

namespace endo::commands
{

/// A file that is removed once nobody needs it any more.
class TemporaryFile
{
  public:
    TemporaryFile() = default;

    /// @param files Where the file is; must outlive this object.
    /// @param path The file.
    TemporaryFile(core::platform::FileSystem const& files, std::filesystem::path path):
        _files { &files }, _path { std::move(path) }
    {
    }

    TemporaryFile(TemporaryFile&& other) noexcept:
        _files { std::exchange(other._files, nullptr) }, _path { std::move(other._path) }
    {
    }

    TemporaryFile& operator=(TemporaryFile&& other) noexcept
    {
        std::swap(_files, other._files);
        std::swap(_path, other._path);
        return *this;
    }

    TemporaryFile(TemporaryFile const&) = delete;
    TemporaryFile& operator=(TemporaryFile const&) = delete;

    ~TemporaryFile() { remove(); }

    /// @return Where the file is; empty if there is none.
    [[nodiscard]] std::filesystem::path const& path() const noexcept { return _path; }

    /// Removes the file, if the system lets it. On Windows that has to wait until nobody reads it.
    void remove()
    {
        if (_files != nullptr && _files->remove(_path))
            _files = nullptr;
    }

  private:
    core::platform::FileSystem const* _files = nullptr; ///< Null if there is no file.
    std::filesystem::path _path;
};

/// A stage of a job that is ready to start.
struct JobStage
{
    StageSummary summary;                                       ///< For its end.
    std::optional<platform::SpawnConfig> config = std::nullopt; ///< What to start, without the group.
    std::shared_ptr<void const> streams = nullptr;              ///< Keeps the handles in it open.
    std::function<Ending()> runHere;                            ///< Runs the stage if there is no config.
};

/// A job that is ready to start.
struct JobPlan
{
    std::vector<JobStage> stages;                           ///< In the order of the pipeline.
    std::string text;                                       ///< What the user wrote.
    TemporaryFile input;                                    ///< What the first stage reads, if anything.
    Placement placement = Placement::Foreground;            ///< Whether to wait for it.
    ClosedPipeRule closedPipeRule = ClosedPipeRule::Signal; ///< When a stage has not failed.
    std::function<std::thread(std::function<void()> run)> startThread; ///< Services::startThread.
};

} // namespace endo::commands
