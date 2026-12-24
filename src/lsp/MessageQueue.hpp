// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <istream>
#include <mutex>
#include <optional>
#include <thread>

#include <nlohmann/json.hpp>

namespace endo::lsp
{

/// Reads the messages of an editor in a thread of its own. So it is known which ones wait while an earlier
/// one is answered.
class MessageQueue
{
  public:
    /// Starts to read. The thread ends behind the notification `exit`, or at the end of the input.
    /// @param input Where the messages come from; must outlive this object, and nobody else may read it.
    explicit MessageQueue(std::istream& input);

    MessageQueue(MessageQueue const&) = delete;
    MessageQueue(MessageQueue&&) = delete;
    MessageQueue& operator=(MessageQueue const&) = delete;
    MessageQueue& operator=(MessageQueue&&) = delete;

    /// Waits for the thread, so for `exit` or the end of the input.
    ~MessageQueue();

    /// Waits for the next message and takes it.
    /// @return The message, which is_discarded() if it is no JSON; nothing if there are no more.
    [[nodiscard]] std::optional<nlohmann::json> next();

    /// @return Whether the text of a change does not matter any more: only changes of documents wait right
    ///         behind it, and one of them is a later one of the same document. The answer to a request in
    ///         between can depend on the text.
    /// @param message The message that next() returned last. For all but such changes, the answer is no.
    [[nodiscard]] bool isOutdated(nlohmann::json const& message);

    /// Waits until so many messages wait, or no more come. For tests.
    /// @param count How many.
    void waitFor(std::size_t count);

  private:
    void read(std::istream& input);

    std::mutex _mutex;
    std::condition_variable _hasChanged;
    std::deque<nlohmann::json> _waiting; ///< In the order they came.
    bool _hasEnded = false;              ///< Whether no more come.
    std::thread _thread;                 ///< Last, as it uses the others.
};

} // namespace endo::lsp
