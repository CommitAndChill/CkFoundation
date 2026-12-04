#include "CkCue_Module.h"

#define LOCTEXT_NAMESPACE "FCkCueModule"

namespace ck_cue_subsystem_base
{
    auto Register_CueRelayHandler() -> void;
    auto Unregister_CueRelayHandler() -> void;
}

void FCkCueModule::StartupModule()
{
    ck_cue_subsystem_base::Register_CueRelayHandler();
}

void FCkCueModule::ShutdownModule()
{
    ck_cue_subsystem_base::Unregister_CueRelayHandler();
}

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FCkCueModule, CkCue)
