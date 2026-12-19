// Machine-scoped preferences store (S3-SETTINGS): persists non-project UTILITY values and text/list preferences
// in a flat text file ("key scope value" and "@key text" lines) with atomic rename on save. Message thread only.
#pragma once

#include "params/Ids.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gui::screens::utility
{
struct Setting;
}

namespace app
{
class MachinePrefsStore final
{
public:
    static constexpr double kFlushIntervalMs = 1000.0;

    explicit MachinePrefsStore(std::filesystem::path file = {}, bool deferWrites = false);
    ~MachinePrefsStore();
    MachinePrefsStore(const MachinePrefsStore&) = delete;
    MachinePrefsStore& operator= (const MachinePrefsStore&) = delete;

    static const gui::screens::utility::Setting* resolveSetting(params::SettingId id) noexcept;

    float get(params::SettingId id, std::uint16_t scope, float defaultValue) const noexcept;
    void setClamped(params::SettingId id, std::uint16_t scope, float value);

    std::string text(std::string_view key) const;
    void setText(std::string_view key, std::string value);
    std::vector<std::string> list(std::string_view key) const;
    void setList(std::string_view key, const std::vector<std::string>& items);

    void setDeferredWrites(bool defer) noexcept { deferWrites_ = defer; }
    bool deferredWrites() const noexcept { return deferWrites_; }
    bool dirty() const noexcept { return dirty_; }
    bool flush();
    bool flushIfDue(double nowMs);
    bool save();
    std::size_t size() const noexcept { return values_.size(); }
    std::uint64_t revision() const noexcept { return revision_; }

private:
    void load();

    std::filesystem::path file_;
    std::map<std::pair<params::SettingId, std::uint16_t>, float> values_;
    std::map<std::string, std::string, std::less<>> texts_;
    std::uint64_t revision_ = 0;
    bool deferWrites_ = false;
    bool dirty_ = false;
    std::optional<double> dirtySinceMs_;
};
} // namespace app
