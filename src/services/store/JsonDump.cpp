#include "services/store/JsonDump.h"

#include "services/store/ModelCodec.h"

#include <charconv>
#include <cstdio>

namespace services::store
{
namespace
{
class Writer
{
public:
    explicit Writer(DumpOptions o) : o_(o) {}
    std::string take() { return std::move(out_) + "\n"; }

    template <typename T>
    void value(const T& v, const T& def)
    {
        if constexpr (std::is_same_v<T, bool>)
            out_ += v ? "true" : "false";
        else if constexpr (std::is_enum_v<T> || std::is_integral_v<T>)
            out_ += std::to_string(static_cast<long long>(v));
        else if constexpr (std::is_floating_point_v<T>)
            number(static_cast<double>(v));
        else if constexpr (std::is_same_v<T, std::string>)
            text(v);
        else if constexpr (codec::IsOptional<T>::value)
        {
            if (! v)
                out_ += "null";
            else
                value(*v, def ? *def : codec::defaultOf<typename T::value_type>());
        }
        else if constexpr (codec::IsStdArray<T>::value)
        {
            using E = typename T::value_type;
            if constexpr (codec::kScalar<E>)
            {
                out_ += '[';
                for (std::size_t i = 0; i < v.size(); ++i)
                {
                    if (i > 0)
                        out_ += ", ";
                    value(v[i], def[i]);
                }
                out_ += ']';
            }
            else
            {
                open('{');
                bool first = true;
                for (std::size_t i = 0; i < v.size(); ++i)
                    if (o_.full || ! (v[i] == def[i]))
                    {
                        key(std::to_string(i), first);
                        value(v[i], def[i]);
                    }
                close('}', first);
            }
        }
        else if constexpr (codec::IsVector<T>::value)
        {
            using E = typename T::value_type;
            open('[');
            bool first = true;
            for (const auto& e : v)
            {
                item(first);
                value(e, codec::defaultOf<E>());
            }
            close(']', first);
        }
        else
            object(v, def);
    }

    template <model::Reflected S>
    void object(const S& s, const S& def)
    {
        open('{');
        bool first = true;
        model::forEachField<S>(
            [&](const auto& field)
            {
                const auto& v = s.*(field.member);
                const auto& d = def.*(field.member);
                if (! o_.full && v == d)
                    return;
                key(field.name, first);
                value(v, d);
            });
        if constexpr (model::HasUnknown<S>)
            for (const auto& [tag, bytes] : s.unknown.fields)
            {
                key("#" + std::to_string(tag), first);
                std::string hex;
                char b[3];
                for (auto x : bytes)
                    std::snprintf(b, sizeof b, "%02x", static_cast<unsigned>(x)), hex += b;
                text("cbor:" + hex);
            }
        close('}', first);
    }

private:
    void newline() { out_ += '\n' + std::string(static_cast<std::size_t>(2 * depth_), ' '); }
    void open(char c)
    {
        out_ += c;
        ++depth_;
    }
    void close(char c, bool empty)
    {
        --depth_;
        if (! empty)
            newline();
        out_ += c;
    }
    void item(bool& first)
    {
        if (! first)
            out_ += ',';
        first = false;
        newline();
    }
    void key(std::string_view k, bool& first)
    {
        item(first);
        text(k);
        out_ += ": ";
    }
    void number(double d)
    {
        if (d != d || d - d != 0) // NaN, ±inf: not JSON
        {
            out_ += "null";
            return;
        }
        char buf[32];
        const auto r = std::to_chars(buf, buf + sizeof buf, d);
        out_.append(buf, r.ptr);
    }
    void text(std::string_view s)
    {
        out_ += '"';
        for (const char c : s)
        {
            if (c == '"' || c == '\\')
                (out_ += '\\') += c;
            else if (static_cast<unsigned char>(c) < 0x20)
            {
                char b[8];
                std::snprintf(b, sizeof b, "\\u%04x", static_cast<unsigned>(c));
                out_ += b;
            }
            else
                out_ += c;
        }
        out_ += '"';
    }

    DumpOptions o_;
    std::string out_;
    int depth_ = 0;
};

template <typename S>
std::string dump(const S& s, DumpOptions o)
{
    Writer w(o);
    w.object(s, codec::defaultOf<S>());
    return w.take();
}
} // namespace

std::string dumpJson(const model::Project& p, DumpOptions o) { return dump(p, o); }
std::string dumpJson(const model::Scene& s, DumpOptions o) { return dump(s, o); }
std::string dumpJson(const model::Track& t, DumpOptions o) { return dump(t, o); }
} // namespace services::store
