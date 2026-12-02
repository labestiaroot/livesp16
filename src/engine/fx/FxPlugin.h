// The engine's side of PLUGIN slots (plan §10.2): the hosted effect an FX slot of type PLUGIN runs (fx/effects/Plugin.h
// fx::HostedEffect), under the engine's name for the modules above it (plugin/adapters/PluginEffect implements it).
// Installed per (scene, FX slot) through EngineBridge::installRaw(InstallKind::FxPlugin, scene, slot, …): the engine
// holds one per scene and slot and gives the current scene's to the FX bank (FxSlotBank::setPlugin); one the bank
// stops running (a scene switch, an uninstall) is dropped there, on the audio thread, before the bridge retires it.
#pragma once

#include "fx/effects/Plugin.h"

namespace engine::fxbank
{
using FxPlugin = ::fx::HostedEffect;
} // namespace engine::fxbank
