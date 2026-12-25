// SPDX-License-Identifier: Apache-2.0
#include <expected>
#include <filesystem>
#include <format>
#include <ranges>
#include <string_view>
#include <utility>

#include <frontend/Analysis.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Modules.hpp>
#include <ide/SemanticTokens.hpp>
#include <playground/Colours.hpp>

namespace endo::playground
{

namespace
{
    /// Modules that are given as texts.
    class GivenModules final: public frontend::ModuleSource
    {
      public:
        explicit GivenModules(std::map<std::string, std::string> texts): _texts { std::move(texts) } {}

        [[nodiscard]] std::expected<frontend::LoadedModule, frontend::ImportError> load(
            std::string_view moduleName, std::filesystem::path const& /*importer*/) override
        {
            auto const name = std::string { moduleName };
            auto const text = _texts.find(name);
            if (text == _texts.end())
                return std::unexpected { frontend::ImportError {
                    .message = std::format("there is no module '{}'", name), .searched = {}, .hint = {} } };
            return frontend::LoadedModule { .name = name,
                                            .path = std::format("{}.endo", name),
                                            .place = {},
                                            .source = text->second,
                                            .location = {},
                                            .interfaceFile = {} };
        }

        [[nodiscard]] std::filesystem::path canonical(std::filesystem::path const& path) const override
        {
            return path;
        }

        void forgetFiles() override {}

      private:
        std::map<std::string, std::string> _texts;
    };
} // namespace

std::vector<ColouredPart> colouredParts(std::string source,
                                        std::string const& file,
                                        std::map<std::string, std::string> modules)
{
    auto files = GivenModules { std::move(modules) };
    auto analyzer = frontend::Analyzer { frontend::Catalogue::builtIn(), files };
    auto const analysis = analyzer.analyze(file, std::move(source));
    auto const& lines = analysis.lines();
    return ide::semanticTokensOf(analysis) | std::views::transform([&](ide::SemanticToken const& token) {
               auto const& range = token.range;
               auto const start = lines.toUtf16({ .line = range.line, .column = range.column });
               auto const end = lines.toUtf16({ .line = range.endLine, .column = range.endColumn });
               return ColouredPart { start.line,
                                     start.character,
                                     end.character - start.character,
                                     std::to_underlying(token.kind),
                                     std::to_underlying(token.modifiers) };
           })
           | std::ranges::to<std::vector>();
}

} // namespace endo::playground
