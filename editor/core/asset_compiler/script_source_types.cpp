#include "script_source_types.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <utility>

namespace unravel::asset_compiler
{
auto is_script_word_char(char c) -> bool
{
    const auto byte = static_cast<unsigned char>(c);
    // A byte of a multi-byte character belongs to an identifier: C# allows letters of every script in one.
    return std::isalnum(byte) != 0 || c == '_' || byte >= 128;
}

auto skip_byte_order_mark(hpp::string_view source) -> hpp::string_view
{
    static constexpr hpp::string_view MARK = "\xEF\xBB\xBF";
    return source.substr(0, MARK.size()) == MARK ? source.substr(MARK.size()) : source;
}

namespace script_source_types_detail
{
constexpr size_t RAW_STRING_QUOTES = 3;

/// Splits a source into words and the punctuation the declarations are read by, without comments, literals and
/// preprocessor lines.
class token_reader
{
public:
    explicit token_reader(hpp::string_view source) : source_(skip_byte_order_mark(source))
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
        while(position_ < source_.size() && is_script_word_char(source_[position_]))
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

/// Counts the type parameters of a "<...>" list while its tokens go by.
class type_parameter_counter
{
public:
    /// @return False when the token does not belong to the list: it did not open yet and does not now, or it is closed.
    auto add(const std::string& token) -> bool
    {
        if(is_closed_ || (depth_ == 0 && token != "<"))
        {
            return false;
        }
        const bool opens = token == "<" || token == "(" || token == "[";
        const bool closes = token == ">" || token == ")" || token == "]";
        count_ += (depth_ == 0 || (depth_ == 1 && token == ",")) ? 1 : 0;
        depth_ += opens ? 1 : closes ? -1 : 0;
        is_closed_ = depth_ == 0;
        return true;
    }

    auto get_count() const -> int
    {
        return count_;
    }

private:
    int count_{};
    int depth_{};
    bool is_closed_{};
};

/// The declarations seen while the tokens go by.
class declaration_reader
{
public:
    void add(const std::string& token)
    {
        if(has_type_)
        {
            if(type_parameters_.add(token))
            {
                return;
            }
            finish_type();
        }
        if(token == "{")
        {
            open_block();
        }
        else if(token == "}")
        {
            close_block();
        }
        else if(hidden_depth_ == 0)
        {
            add_outside_types(token);
        }
        previous_ = token;
    }

    auto take_types() -> std::vector<declared_script_type>
    {
        if(has_type_)
        {
            finish_type();
        }
        return std::move(types_);
    }

private:
    auto get_namespace() const -> const std::string&
    {
        return namespaces_.empty() ? file_namespace_ : namespaces_.back();
    }

    /// The full name of what is declared as `name` where the reader is.
    auto qualify(const std::string& name) const -> std::string
    {
        const auto& outer = get_namespace();
        return outer.empty() ? name : outer + "." + name;
    }

    /// The full name of the namespace whose declaration was just read.
    auto take_declared_namespace() -> std::string
    {
        is_namespace_next_ = false;
        return qualify(std::exchange(declared_namespace_, {}));
    }

    void open_block()
    {
        if(is_namespace_next_)
        {
            namespaces_.push_back(take_declared_namespace());
        }
        else
        {
            ++hidden_depth_;
        }
        forget_modifiers();
    }

    void close_block()
    {
        if(hidden_depth_ > 0)
        {
            --hidden_depth_;
        }
        else if(!namespaces_.empty())
        {
            namespaces_.pop_back();
        }
        forget_modifiers();
    }

    void forget_modifiers()
    {
        is_partial_ = false;
        is_file_local_ = false;
    }

    void add_outside_types(const std::string& token)
    {
        if(token == ";")
        {
            if(is_namespace_next_)
            {
                file_namespace_ = take_declared_namespace();
            }
            is_delegate_ = false;
            forget_modifiers();
        }
        else if(token == "]")
        {
            // The end of an attribute: the modifiers come after it.
            forget_modifiers();
        }
        else if(is_namespace_next_)
        {
            declared_namespace_ += token;
        }
        else if(token == "namespace")
        {
            is_namespace_next_ = true;
        }
        else if(token == "delegate")
        {
            is_delegate_ = true;
            type_.clear();
            type_parameters_ = {};
        }
        else if(is_delegate_)
        {
            add_delegate_token(token);
        }
        else if(is_type_keyword(previous_) && is_script_word_char(token.front()) && token != "where" && !is_type_keyword(token))
        {
            has_type_ = true;
            type_ = token;
            type_parameters_ = {};
        }
        else
        {
            is_partial_ = is_partial_ || token == "partial";
            is_file_local_ = is_file_local_ || token == "file";
        }
    }

    /// A delegate's name is the last word before its parameters, or before its type parameters.
    void add_delegate_token(const std::string& token)
    {
        if(type_parameters_.add(token))
        {
            return;
        }
        if(token == "(" && return_tuple_depth_ == 0 && !type_.empty())
        {
            finish_type();
            is_delegate_ = false;
        }
        else if(token == "(" || token == ")")
        {
            return_tuple_depth_ += token == "(" ? 1 : -1;
        }
        else if(return_tuple_depth_ == 0 && is_script_word_char(token.front()))
        {
            type_ = token;
            type_parameters_ = {};
        }
    }

    /// Adds the type whose name and type parameters were read.
    void finish_type()
    {
        has_type_ = false;
        declared_script_type type;
        type.name = std::move(type_);
        type.full_name = qualify(type.name);
        if(type_parameters_.get_count() > 0)
        {
            type.full_name += "`" + std::to_string(type_parameters_.get_count());
        }
        type.is_partial = is_partial_;
        type_.clear();
        const bool is_known = std::any_of(types_.begin(),
                                          types_.end(),
                                          [&](const declared_script_type& known)
                                          {
                                              return known.full_name == type.full_name;
                                          });
        if(!is_file_local_ && !is_known)
        {
            types_.push_back(std::move(type));
        }
        forget_modifiers();
    }

    std::vector<declared_script_type> types_;
    /// The full names of the open namespace blocks.
    std::vector<std::string> namespaces_;
    /// How many other blocks are open in them: what they hold is not declared outside types.
    int hidden_depth_{};
    std::string previous_;
    /// The namespace of a "namespace X;" line.
    std::string file_namespace_;
    /// The name after the "namespace" being read.
    std::string declared_namespace_;
    /// The type being read: its name, then its type parameters.
    std::string type_;
    type_parameter_counter type_parameters_;
    int return_tuple_depth_{};
    bool has_type_{};
    bool is_namespace_next_{};
    bool is_delegate_{};
    bool is_partial_{};
    bool is_file_local_{};
};
} // namespace script_source_types_detail

auto get_declared_script_types(hpp::string_view source) -> std::vector<declared_script_type>
{
    script_source_types_detail::token_reader tokens(source);
    script_source_types_detail::declaration_reader declarations;
    for(auto token = tokens.next(); !token.empty(); token = tokens.next())
    {
        declarations.add(token);
    }
    return declarations.take_types();
}

auto get_script_words(hpp::string_view source) -> std::unordered_set<std::string>
{
    std::unordered_set<std::string> words;
    script_source_types_detail::token_reader tokens(source);
    for(auto token = tokens.next(); !token.empty(); token = tokens.next())
    {
        if(is_script_word_char(token.front()))
        {
            words.insert(std::move(token));
        }
    }
    return words;
}
} // namespace unravel::asset_compiler
