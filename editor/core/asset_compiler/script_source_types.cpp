#include "script_source_types.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>

namespace unravel::asset_compiler
{
namespace script_source_types_detail
{
constexpr size_t RAW_STRING_QUOTES = 3;

auto is_word_char(char c) -> bool
{
    const auto byte = static_cast<unsigned char>(c);
    // A byte of a multi-byte character belongs to an identifier: C# allows letters of every script in one.
    return std::isalnum(byte) != 0 || c == '_' || byte >= 128;
}

/// Splits a source into words and the punctuation the declarations are read by, without comments, literals and
/// preprocessor lines.
class token_reader
{
public:
    explicit token_reader(hpp::string_view source) : source_(source)
    {
    }

    /// The next token: a word, or one character. Empty at the end.
    auto next() -> std::string
    {
        while(position_ < source_.size())
        {
            const char c = source_[position_];
            if(c == '\n' || std::isspace(static_cast<unsigned char>(c)) != 0)
            {
                is_line_start_ = is_line_start_ || c == '\n';
                ++position_;
            }
            else if(is_at("//") || (c == '#' && is_line_start_))
            {
                skip_past("\n", position_);
                is_line_start_ = true;
            }
            else if(is_at("/*"))
            {
                skip_past("*/", position_ + 2);
            }
            else if(c == '"')
            {
                skip_string(position_ > 0 && is_verbatim_prefix());
            }
            else if(c == '\'')
            {
                skip_quoted('\'');
            }
            else
            {
                is_line_start_ = false;
                return read_token();
            }
        }
        return {};
    }

private:
    auto is_at(hpp::string_view text) const -> bool
    {
        return source_.substr(position_, text.size()) == text;
    }

    void skip_past(hpp::string_view text, size_t from)
    {
        const auto found = source_.find(text, from);
        position_ = found == hpp::string_view::npos ? source_.size() : found + text.size();
    }

    /// Whether the quote at the position opens a verbatim string: @", $@" or @$".
    auto is_verbatim_prefix() const -> bool
    {
        const char before = source_[position_ - 1];
        return before == '@' || (before == '$' && position_ > 1 && source_[position_ - 2] == '@');
    }

    void skip_string(bool is_verbatim)
    {
        const auto quotes_end = std::min(source_.find_first_not_of('"', position_), source_.size());
        const auto quotes = quotes_end - position_;
        if(!is_verbatim && quotes >= RAW_STRING_QUOTES)
        {
            skip_past(source_.substr(position_, quotes), quotes_end);
        }
        else if(is_verbatim)
        {
            skip_verbatim();
        }
        else
        {
            skip_quoted('"');
        }
    }

    /// A verbatim string ends at a quote that no second one follows.
    void skip_verbatim()
    {
        for(++position_; position_ < source_.size(); ++position_)
        {
            if(source_[position_] != '"')
            {
                continue;
            }
            if(position_ + 1 >= source_.size() || source_[position_ + 1] != '"')
            {
                break;
            }
            ++position_;
        }
        position_ = std::min(position_ + 1, source_.size());
    }

    /// An ordinary literal ends at its quote, or at the end of its line when it is not closed.
    void skip_quoted(char quote)
    {
        for(++position_; position_ < source_.size() && source_[position_] != quote && source_[position_] != '\n'; ++position_)
        {
            position_ += source_[position_] == '\\' ? 1 : 0;
        }
        position_ = std::min(position_ + 1, source_.size());
    }

    auto read_token() -> std::string
    {
        const auto begin = position_;
        while(position_ < source_.size() && is_word_char(source_[position_]))
        {
            ++position_;
        }
        position_ = std::max(position_, begin + 1);
        return std::string(source_.substr(begin, position_ - begin));
    }

    hpp::string_view source_;
    size_t position_{};
    bool is_line_start_{true};
};

auto is_type_keyword(const std::string& token) -> bool
{
    static constexpr std::array<const char*, 5> KEYWORDS = {"class", "struct", "interface", "enum", "record"};
    return std::any_of(KEYWORDS.begin(),
                       KEYWORDS.end(),
                       [&](const char* keyword)
                       {
                           return token == keyword;
                       });
}

/// The declarations seen while the tokens go by.
class declaration_reader
{
public:
    void add(const std::string& token)
    {
        if(token == "{")
        {
            // A block opened by "namespace X" holds declarations as the file itself does; any other hides them.
            scopes_.push_back(is_namespace_next_);
            is_namespace_next_ = false;
        }
        else if(token == "}")
        {
            if(!scopes_.empty())
            {
                scopes_.pop_back();
            }
        }
        else if(is_outside_types())
        {
            add_outside_types(token);
        }
        previous_ = token;
    }

    auto take_types() -> std::vector<std::string>
    {
        return std::move(types_);
    }

private:
    auto is_outside_types() const -> bool
    {
        return std::all_of(scopes_.begin(),
                           scopes_.end(),
                           [](bool is_namespace)
                           {
                               return is_namespace;
                           });
    }

    void add_outside_types(const std::string& token)
    {
        if(token == ";")
        {
            is_namespace_next_ = false;
            is_delegate_ = false;
        }
        else if(token == "namespace")
        {
            is_namespace_next_ = true;
        }
        else if(token == "delegate")
        {
            is_delegate_ = true;
        }
        else if(is_delegate_)
        {
            // A delegate's name is the last word before its parameters, or before its type parameters.
            add_delegate_token(token);
        }
        else if(is_type_keyword(previous_) && is_word_char(token.front()) && token != "where" && !is_type_keyword(token))
        {
            add_type(token);
        }
    }

    void add_delegate_token(const std::string& token)
    {
        if(token == "(")
        {
            add_type(delegate_name_);
            is_delegate_ = false;
        }
        else if(is_word_char(token.front()) && type_parameter_depth_ == 0)
        {
            delegate_name_ = token;
        }
        type_parameter_depth_ += token == "<" ? 1 : token == ">" ? -1 : 0;
    }

    void add_type(const std::string& name)
    {
        if(!name.empty() && std::find_if(types_.begin(), types_.end(), [&](const auto& type) { return type == name; }) == types_.end())
        {
            types_.push_back(name);
        }
    }

    std::vector<std::string> types_;
    std::vector<bool> scopes_;
    std::string previous_;
    std::string delegate_name_;
    int type_parameter_depth_{};
    bool is_namespace_next_{};
    bool is_delegate_{};
};
} // namespace script_source_types_detail

auto get_declared_script_types(hpp::string_view source) -> std::vector<std::string>
{
    script_source_types_detail::token_reader tokens(source);
    script_source_types_detail::declaration_reader declarations;
    for(auto token = tokens.next(); !token.empty(); token = tokens.next())
    {
        declarations.add(token);
    }
    return declarations.take_types();
}
} // namespace unravel::asset_compiler
