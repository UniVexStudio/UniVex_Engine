// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#pragma once

#include "i_asset_importer.h"

namespace AE::Audio {

/// Registers the bounded raw PCM16 WAV importer for `.wav`. The importer decodes through the
/// decoder-independent WAV/PCM16 contracts, persists one normalized interleaved AudioAsset as a
/// `.aeaudio` envelope, and owns no stream cursor, mixer, voice, device, or platform backend.
void RegisterWavImporter(AE::Asset::IAssetImporter& importer);

} // namespace AE::Audio
