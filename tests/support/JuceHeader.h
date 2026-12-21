#pragma once

// JUCE header for the test programs that link cantor_plugin_testable (JUCE and the plug-in sources
// compiled once, shared by the QA apps). Mirrors the header juce_generate_juce_header writes.

#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_extra/juce_gui_extra.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_graphics/juce_graphics.h>
#include <juce_events/juce_events.h>
#include <juce_core/juce_core.h>
#include <juce_data_structures/juce_data_structures.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_devices/juce_audio_devices.h>

#if ! DONT_SET_USING_JUCE_NAMESPACE
using namespace juce;
#endif

#if ! JUCE_DONT_DECLARE_PROJECTINFO
namespace ProjectInfo
{
    const char* const  projectName    = "Cantor tests";
    const char* const  companyName    = "HappyAccidents";
    const char* const  versionString  = "0.1.0";
    const int          versionNumber  =  0x100;
}
#endif
