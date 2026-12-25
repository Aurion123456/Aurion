#pragma once

#include <cstdint>
#include <string>

namespace EmbeddedScripts
{

enum class Id : uint32_t
{
    None = 0,
    JobStart,
    JobPoll,
    Preamble,
    BodyExecute,
    BodyConsole,
    BodyChildren,
    BodyFind,
    BodyProps,
    BodyDecompile,
    BodyGameInfo,
    BodyApiManifest,
    BodySetProperty,
    BodySetAttributes,
    PerfWrapper,
    MessageBox,
    DirectoryWatcher,
    EnvSignal,
    EnvWebsocket,
    EnvJson,
    EnvActorEvents,
    EnvTimeFilter,
    EnvOutput,
    EnvBanner,
    EnvInput,
    EnvLoadedModules,
    UiExplorer,
    UiProperties,
    UiToolHelpers,
    UiToolPick,
    ActorSignal,
    ActorIsParallel,
    BridgeResolvePath,
    BridgeExplorerProps,
    BridgeExplorerSetProp,
    BridgeExplorerDelete,
    RemoteSpyWatcher,
    Count,
};




const std::string& Get(Id id);
}
