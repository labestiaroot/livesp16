#include "Json.h"

#include <algorithm>
#include <cstdlib>
#include <cstdio>

namespace golden::json
{
namespace
{
const Value& nullValue()
{
    static const Value v;
    return v;
}
} // namespace

class Parser
{
public:
    explicit Parser(std::string_view t) : t_(t) {}

    std::string run(Value& out)
    {
        ws();
        if (! value(out, 0))
            return error_;
        ws();
        if (p_ != t_.size())
            fail("trailing characters");
        return error_;
    }

private:
    bool fail(const char* what)
    {
        if (error_.empty())
        {
            int line = 1;
            for (std::size_t i = 0; i < p_ && i < t_.size(); ++i)
                line += t_[i] == '\n' ? 1 : 0;
            error_ = "line " + std::to_string(line) + ": " + what;
        }
        return false;
    }
    void ws()
    {
        while (p_ < t_.size() && (t_[p_] == ' ' || t_[p_] == '\t' || t_[p_] == '\n' || t_[p_] == '\r'))
            ++p_;
    }
    bool literal(std::string_view w)
    {
        if (t_.substr(p_, w.size()) != w)
            return fail("unknown literal");
        p_ += w.size();
        return true;
    }
    static int hex(char c)
    {
        if (c >= '0' && c <= '9')
            return c - '0';
        if (c >= 'a' && c <= 'f')
            return c - 'a' + 10;
        if (c >= 'A' && c <= 'F')
            return c - 'A' + 10;
        return -1;
    }
    static void utf8(std::string& s, unsigned cp)
    {
        if (cp < 0x80)
            s += static_cast<char>(cp);
        else if (cp < 0x800)
        {
            s += static_cast<char>(0xC0 | (cp >> 6));
            s += static_cast<char>(0x80 | (cp & 0x3F));
        }
        else if (cp < 0x10000)
        {
            s += static_cast<char>(0xE0 | (cp >> 12));
            s += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            s += static_cast<char>(0x80 | (cp & 0x3F));
        }
        else
        {
            s += static_cast<char>(0xF0 | (cp >> 18));
            s += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            s += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            s += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }
    bool hex4(unsigned& cp)
    {
        if (p_ + 4 > t_.size())
            return fail("short \\u escape");
        cp = 0;
        for (int k = 0; k < 4; ++k)
        {
            const int h = hex(t_[p_++]);
            if (h < 0)
                return fail("bad \\u escape");
            cp = cp * 16 + static_cast<unsigned>(h);
        }
        return true;
    }
    bool string(std::string& s)
    {
        ++p_; // the quote
        while (p_ < t_.size() && t_[p_] != '"')
        {
            const char c = t_[p_++];
            if (static_cast<unsigned char>(c) < 0x20)
                return fail("control character in a string");
            if (c != '\\')
            {
                s += c;
                continue;
            }
            if (p_ >= t_.size())
                return fail("unfinished escape");
            switch (const char e = t_[p_++])
            {
                case '"':
                case '\\':
                case '/': s += e; break;
                case 'b': s += '\b'; break;
                case 'f': s += '\f'; break;
                case 'n': s += '\n'; break;
                case 'r': s += '\r'; break;
                case 't': s += '\t'; break;
                case 'u':
                {
                    unsigned cp = 0;
                    if (! hex4(cp))
                        return false;
                    if (cp >= 0xD800 && cp < 0xDC00 && t_.substr(p_, 2) == "\\u")
                    {
                        p_ += 2;
                        unsigned lo = 0;
                        if (! hex4(lo))
                            return false;
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    }
                    utf8(s, cp);
                    break;
                }
                default: return fail("unknown escape");
            }
        }
        if (p_ >= t_.size())
            return fail("unterminated string");
        ++p_;
        return true;
    }
    bool number(Value& v)
    {
        const std::string text(t_.substr(p_, std::min<std::size_t>(64, t_.size() - p_)));
        char* end = nullptr;
        v.number_ = std::strtod(text.c_str(), &end);
        if (end == text.c_str())
            return fail("bad number");
        p_ += static_cast<std::size_t>(end - text.c_str());
        v.type_ = Value::Type::Number;
        return true;
    }
    bool value(Value& v, int depth)
    {
        if (depth > 64)
            return fail("nested too deeply");
        if (p_ >= t_.size())
            return fail("unexpected end");
        const char c = t_[p_];
        if (c == '{')
        {
            ++p_;
            v.type_ = Value::Type::Object;
            ws();
            if (p_ < t_.size() && t_[p_] == '}')
                return ++p_, true;
            for (;;)
            {
                ws();
                if (p_ >= t_.size() || t_[p_] != '"')
                    return fail("expected a key");
                std::string key;
                if (! string(key))
                    return false;
                ws();
                if (p_ >= t_.size() || t_[p_] != ':')
                    return fail("expected ':'");
                ++p_;
                ws();
                Value item;
                if (! value(item, depth + 1))
                    return false;
                v.members_.emplace_back(std::move(key), std::move(item));
                ws();
                if (p_ < t_.size() && t_[p_] == ',')
                {
                    ++p_;
                    continue;
                }
                if (p_ < t_.size() && t_[p_] == '}')
                    return ++p_, true;
                return fail("expected ',' or '}'");
            }
        }
        if (c == '[')
        {
            ++p_;
            v.type_ = Value::Type::Array;
            ws();
            if (p_ < t_.size() && t_[p_] == ']')
                return ++p_, true;
            for (;;)
            {
                ws();
                Value item;
                if (! value(item, depth + 1))
                    return false;
                v.items_.push_back(std::move(item));
                ws();
                if (p_ < t_.size() && t_[p_] == ',')
                {
                    ++p_;
                    continue;
                }
                if (p_ < t_.size() && t_[p_] == ']')
                    return ++p_, true;
                return fail("expected ',' or ']'");
            }
        }
        if (c == '"')
        {
            v.type_ = Value::Type::String;
            return string(v.string_);
        }
        if (c == 't' || c == 'f')
        {
            v.type_ = Value::Type::Bool;
            v.bool_ = c == 't';
            return literal(c == 't' ? "true" : "false");
        }
        if (c == 'n')
            return literal("null");
        return number(v);
    }

    std::string_view t_;
    std::size_t p_ = 0;
    std::string error_;
};

bool Value::has(std::string_view key) const noexcept
{
    for (const auto& [k, v] : members_)
        if (k == key)
            return true;
    return false;
}

const Value& Value::operator[](std::string_view key) const noexcept
{
    for (const auto& [k, v] : members_)
        if (k == key)
            return v;
    return nullValue();
}

const Value& Value::operator[](std::size_t index) const noexcept
{
    return type_ == Type::Array && index < items_.size() ? items_[index] : nullValue();
}

std::string parse(std::string_view text, Value& out)
{
    out = Value {};
    return Parser(text).run(out);
}

std::string parseFile(const std::string& path, Value& out)
{
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (f == nullptr)
        return "cannot open " + path;
    std::string text;
    char buf[4096];
    for (std::size_t got; (got = std::fread(buf, 1, sizeof buf, f)) > 0;)
        text.append(buf, got);
    const bool failed = std::ferror(f) != 0;
    std::fclose(f);
    if (failed)
        return "cannot read " + path;
    return parse(text, out);
}
} // namespace golden::json
