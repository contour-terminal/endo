// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/FileSystem.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>

#include <verifier/Solver.hpp>

/// @file KeptProofs.hpp
/// Keeps what a solver has shown, so that a program that has not changed starts without asking it again.
namespace endo::verifier
{

/// Has questions with an answer that never changes.
class ProofStore
{
  public:
    ProofStore() = default;
    ProofStore(ProofStore const&) = delete;
    ProofStore(ProofStore&&) = delete;
    ProofStore& operator=(ProofStore const&) = delete;
    ProofStore& operator=(ProofStore&&) = delete;
    virtual ~ProofStore() = default;

    /// @param key Stands for a question, its answer and the solver.
    /// @return Whether it was kept.
    [[nodiscard]] virtual bool contains(std::string const& key) = 0;

    /// Keeps a key. If that is not possible, the question is only asked again next time.
    /// @param key See contains().
    virtual void add(std::string const& key) = 0;
};

/// Keeps the keys for one program in a file with a line for each. Several endo can use it at the same time.
class ProofFile final: public ProofStore
{
  public:
    /// @param files The file system; must outlive this object.
    /// @param file The file. It and its folder are made when they are needed.
    ProofFile(core::platform::FileSystem const& files, std::filesystem::path file);

    [[nodiscard]] bool contains(std::string const& key) override;
    void add(std::string const& key) override;

  private:
    /// @return The keys in the file, which is read once.
    [[nodiscard]] std::set<std::string>& keys();

    core::platform::FileSystem const* _files; ///< Never null.
    std::filesystem::path _file;
    std::optional<std::set<std::string>> _keys; ///< Nothing before the file is read.
};

/// Asks a solver only about what it has not shown before. The key of a question is its whole text for the
/// solver, so a program that means something else has other keys. That a solver has given up is not kept.
class KeptProofs final: public Solver
{
  public:
    /// Gives the solver, or says why it cannot be asked.
    using Open = std::function<std::expected<std::unique_ptr<Solver>, SolverError>()>;

    /// @param open Called when the first question has to be asked.
    /// @param identity What tells the solver from every other one, known without starting it.
    /// @param store Has the keys.
    KeptProofs(Open open, std::string identity, std::unique_ptr<ProofStore> store);

    [[nodiscard]] std::string identity() const override { return _identity; }

    [[nodiscard]] std::expected<Verdict, SolverError> decide(Terms const& terms,
                                                             Question const& question) override;

  private:
    Open _open;
    std::string _identity;
    std::unique_ptr<ProofStore> _store; ///< Never null.
    std::unique_ptr<Solver> _solver;    ///< Null before the first question that has to be asked.
};

} // namespace endo::verifier
