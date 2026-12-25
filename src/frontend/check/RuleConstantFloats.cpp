// SPDX-License-Identifier: Apache-2.0
#include <cmath>
#include <optional>
#include <tuple>
#include <unordered_map>
#include <variant>

#include <frontend/check/NumberText.hpp>
#include <frontend/check/RuleParts.hpp>
#include <frontend/check/RuleWalk.hpp>

namespace endo::frontend
{

namespace
{
    /// Computes what is made only of numbers, and finds what gives not-a-number. A name is not followed: this
    /// is what a reader sees at the place, and the rest shows when the program runs.
    class ConstantFloats: public RuleWalk
    {
      public:
        ConstantFloats(TypedFile const& file, Reports& reports): _file { file }, _reports { reports } {}

        void found(syntax::Expr const& expr, syntax::Binary const& /*node*/) { std::ignore = valueOf(expr); }

      private:
        /// @return The value of a constant; nothing for anything else, and for one that has been reported.
        std::optional<double> valueOf(syntax::Expr const& expr)
        {
            if (auto const known = _values.find(expr.id); known != _values.end())
                return known->second;
            auto const value = compute(expr);
            _values.emplace(expr.id, value);
            return value;
        }

        [[nodiscard]] std::optional<double> compute(syntax::Expr const& expr)
        {
            if (auto const* const paren = std::get_if<syntax::Paren>(&expr.node))
                return valueOf(*paren->inner);
            auto const* const type = typeOfNode(_file, expr.id);
            auto const* const primitive =
                type == nullptr ? nullptr : std::get_if<typedtree::PrimitiveType>(type);
            if (primitive == nullptr
                || (primitive->primitive != typedtree::Primitive::F32
                    && primitive->primitive != typedtree::Primitive::F64))
                return std::nullopt;
            if (auto const* const number = std::get_if<syntax::NumberLit>(&expr.node))
                return floatOf(number->text, primitive->primitive);
            if (auto const* const unary = std::get_if<syntax::Unary>(&expr.node))
                return unary->op == syntax::UnaryOp::Negate
                           ? valueOf(*unary->operand).transform([](double value) { return -value; })
                           : std::nullopt;
            auto const* const binary = std::get_if<syntax::Binary>(&expr.node);
            if (binary == nullptr)
                return std::nullopt;
            auto const left = valueOf(*binary->left);
            auto const right = valueOf(*binary->right);
            auto const result = left && right ? apply(binary->op, *left, *right) : std::nullopt;
            if (!result)
                return std::nullopt;
            if (std::isnan(*result))
            {
                _reports.error(expr.range,
                               "this is not a number",
                               "test the operands first, as in: if b == 0.0 then … else a / b");
                return std::nullopt;
            }
            // After each step, as the program does it.
            return primitive->primitive == typedtree::Primitive::F32
                       ? static_cast<double>(static_cast<float>(*result))
                       : *result;
        }

        /// @return The result as the program computes it; nothing for an operator that gives no such number.
        [[nodiscard]] static std::optional<double> apply(syntax::BinaryOp op, double left, double right)
        {
            using enum syntax::BinaryOp;
            switch (op)
            {
                case Add: return left + right;
                case Subtract: return left - right;
                case Multiply: return left * right;
                case Divide: return left / right;
                case Remainder: return std::fmod(left, right);
                case Power: return std::pow(left, right);
                default: return std::nullopt;
            }
        }

        TypedFile const& _file;
        Reports& _reports;
        std::unordered_map<syntax::NodeId, std::optional<double>> _values;
    };
} // namespace

void checkConstantFloats(RuleInput const& input, Reports& reports)
{
    auto walk = ConstantFloats { input.file, reports };
    walk.visitAll(input.file.resolved.file);
}

} // namespace endo::frontend
