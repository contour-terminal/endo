// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <span>
#include <utility>
#include <variant>

#include <frontend/syntax/LostNames.hpp>
#include <ide/InlayHints.hpp>
#include <ide/SymbolType.hpp>
#include <ide/TreeWalk.hpp>

namespace endo::ide
{

using namespace frontend;

namespace
{
    /// Collects the types that are not written.
    class HintFinder
    {
      public:
        HintFinder(Analysis const& analysis, SourceRange const& range):
            _analysis { analysis }, _range { range }
        {
        }

        [[nodiscard]] std::vector<TypeHint> run() &&
        {
            forEachNode(_analysis.tree(), [this](auto const& node) {
                std::visit([&](auto const& part) { look(part); }, node.node);
            });
            std::ranges::sort(_hints, {}, &TypeHint::position);
            return std::move(_hints);
        }

      private:
        void look(syntax::Let const& let)
        {
            for (auto const& binding: let.bindings)
            {
                lookAt(binding.parameters);
                if (binding.type)
                    continue;
                if (binding.parameters.empty())
                    addNames(*binding.target);
                else if (auto const type = _analysis.typeOf(binding.target->id))
                    add(endOf(binding.head), resultOf(*type, binding.parameters.size()));
            }
        }

        void look(syntax::Lambda const& lambda)
        {
            // Nobody has written the parameter of the condition of an element.
            if (lambda.purpose == syntax::LambdaPurpose::Program)
                lookAt(lambda.parameters);
        }

        void look(syntax::For const& loop) { addNames(*loop.pattern); }

        void look(syntax::Comprehension const& comprehension)
        {
            for (auto const& generator: comprehension.generators)
                addNames(*generator.pattern);
        }

        template <typename Part>
        void look(Part const& /*part*/)
        {
        }

        void lookAt(std::span<syntax::Parameter const> parameters)
        {
            for (auto const& parameter: parameters)
                if (!parameter.type)
                    addNames(*parameter.pattern);
        }

        /// Adds the type of each name in a pattern.
        void addNames(syntax::Pattern const& pattern)
        {
            syntax::forEachName(pattern, [this](syntax::Pattern const& name) {
                if (auto const type = _analysis.typeOf(name.id))
                    add(endOf(name.range), *type);
            });
        }

        void add(SourcePosition position, Scheme const& type)
        {
            if (startOf(_range) <= position && position <= endOf(_range))
                _hints.push_back({ .position = position, .type = toString(type) });
        }

        Analysis const& _analysis;
        SourceRange _range;
        std::vector<TypeHint> _hints;
    };
} // namespace

std::vector<TypeHint> typeHintsIn(Analysis const& analysis, SourceRange const& range)
{
    return HintFinder { analysis, range }.run();
}

} // namespace endo::ide
