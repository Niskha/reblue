/**
 * @file    core/settings.cpp
 * @license BSD 3-Clause, see LICENSE
 */
#include "core/settings.h"

#include "core/cvar_table.h"
#include "core/bind_defaults.h"
#include "core/toml_file.h"

#include "core/build_info.h"

#include <filesystem>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include <rex/path_settings.h>
#include <rex/platform/file.h>
#include <rex/settings_registry.h>
#include <rex/title.h>

namespace bd {
namespace {

UpdateChannel ChannelOfName(const std::string &name) {
  return name == ToString(UpdateChannel::Nightly) ? UpdateChannel::Nightly
                                                  : UpdateChannel::Stable;
}

} // namespace

rex::SettingBase *FindSetting(std::string_view name) {
  auto found = rex::GetSettingsRegistry().Find(name);
  return found ? *found : nullptr;
}

bool CvarSet(std::string_view name, std::string_view value) {
  return rex::GetSettingsRegistry().SetText(name, value).has_value();
}

std::string CvarGet(std::string_view name) {
  const rex::SettingBase *setting = FindSetting(name);
  return setting ? setting->GetText() : std::string();
}

bool CvarIsSet(std::string_view name) {
  const rex::SettingBase *setting = FindSetting(name);
  return setting && setting->GetLayer() > rex::SettingLayer::kTitle;
}

bool CvarReset(std::string_view name) {
  return rex::GetSettingsRegistry().Reset(name).has_value();
}

// The registry saves every setting whose text differs from the SDK's compiled default, which every
// pad button this game sets at the title layer does (core/bind_defaults.h): a file holding them keeps
// the layout of the day over every later default. A button still at this build's default is dropped
// from the file again, so the next layout reaches the player and a key they chose stays.
rex::Result<void> SaveConfig(const std::filesystem::path &file) {
  if (auto saved = rex::GetSettingsRegistry().Save(file); !saved)
    return saved;
  std::optional<toml::table> loaded = LoadTOML(file);
  toml::table *hid = loaded ? (*loaded)["hid"].as_table() : nullptr;
  if (!hid)
    return {};
  std::vector<std::string> defaults;
  for (auto &&[key, node] : *hid) {
    const std::string setting = "hid." + std::string(key.str());
    const std::optional<std::string> text = node.value<std::string>();
    if (text && binds::IsDefault(setting, *text, binds::kBrowser))
      defaults.emplace_back(key.str());
  }
  if (defaults.empty())
    return {};
  for (const std::string &key : defaults)
    hid->erase(key);
  if (hid->empty())
    loaded->erase("hid");
  std::ostringstream text;
  text << *loaded;
  return rex::platform::WriteHostFile(file, text.str());
}

namespace cvars {

Table &Table::Get() {
  static Table *table = new Table();
  return *table;
}

} // namespace cvars

const char *ToString(UpdateChannel channel) {
  switch (channel) {
  case UpdateChannel::Nightly:
    return "nightly";
  case UpdateChannel::Stable:
    break;
  }
  return "stable";
}

UpdateChannel GetUpdateChannel() {
  return ChannelOfName(bd::cvars::Get().update_channel.Get());
}

std::string GetUpdateURL() {
  const std::string base = bd::cvars::Get().update_base.Get();
  return base.empty() ? std::string()
                      : base + "/manifest/" + ToString(GetUpdateChannel()) +
                            ".toml";
}

} // namespace bd
