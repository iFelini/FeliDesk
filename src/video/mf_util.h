// Shared Media Foundation startup helper.
#pragma once
#include <strmif.h>  // ICodecAPI
#include <codecapi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wmcodecdsp.h>

#include "core/util.h"

namespace fd::video {

inline void startMediaFoundation() {
    static const HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    checkHr(hr, "Media Foundation is not available (Windows N editions need the Media Feature Pack)");
}

}  // namespace fd::video
